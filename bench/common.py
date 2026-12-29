"""Shared by the benchmarks: builds of git refs, the measuring lock, statistics and machine details."""

import argparse
import ctypes
import fcntl
import hashlib
import io
import json
import os
import platform
import pwd
import shlex
import shutil
import subprocess
import sys
import tarfile
import time
from datetime import datetime, timezone
from math import comb
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parent.parent
BENCH = ROOT / 'bench'
# HOME may be a throwaway folder in a disposable session, but builds should be kept.
HOME = Path(pwd.getpwuid(os.getuid()).pw_dir)
CACHE = Path(os.environ.get('KOI_BENCH_CACHE', HOME / '.cache/koi-pond-bench'))
WORK = 'work'
DEFAULT_SIZE = (1920, 1080)
# The last commit before performance work began.
BASE = '581a892'


def add_size_option(parser):
    def dimension(value):
        pixels = int(value)
        if not 8 <= pixels <= 8192:
            raise argparse.ArgumentTypeError('Each dimension must be between 8 and 8192 pixels.')
        return pixels
    parser.add_argument('--size', type=dimension, nargs=2, metavar=('WIDTH', 'HEIGHT'), default=DEFAULT_SIZE,
                        help='output size in pixels (default 1920 1080)')


def run(*args, **options):
    return subprocess.run(args, check=True, text=True, stdout=subprocess.PIPE, **options).stdout


def git(*args):
    return run('git', '-C', str(ROOT), *args).strip()


def read(path, default=None):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return default


def log(*text):
    print(*text, file=sys.stderr, flush=True)


# --- Builds ---


class Build:
    """A clean copy of one ref, built outside the repository so nothing in it changes."""

    def __init__(self, ref):
        self.ref = ref
        if ref == WORK:
            self.commit = git('rev-parse', 'HEAD')
            names = git('ls-files', '-co', '--exclude-standard', '-z').split('\0')
            # bench/ and tests/ don't end up in the wallpaper.
            files = sorted(n for n in names if n and not n.startswith(('bench/', 'tests/')) and (ROOT / n).is_file())
            digest = hashlib.sha256()
            for name in files:
                digest.update(name.encode() + b'\0' + (ROOT / name).read_bytes() + b'\0')
            self.dirty = bool(git('status', '--porcelain', '--', ':!bench', ':!tests'))
            self.key = f'work-{digest.hexdigest()[:12]}'
        else:
            self.commit = git('rev-parse', '--verify', f'{ref}^{{commit}}')
            self.dirty = False
            self.key = self.commit[:12]
        self.label = f'work ({self.commit[:7]}{"+" if self.dirty else ""})' if ref == WORK else self.commit[:7]
        compiler = hashlib.sha256(run('g++', '--version').encode()).hexdigest()[:8]
        self.dir = CACHE / 'builds' / f'{self.key}-{compiler}'
        self.src = self.dir / 'src'
        if not self.src.exists():
            partial = self.dir / f'src.{os.getpid()}'
            partial.mkdir(parents=True)
            if ref == WORK:
                for name in files:
                    (partial / name).parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(ROOT / name, partial / name)
            else:
                archive = subprocess.run(('git', '-C', str(ROOT), 'archive', self.commit), check=True,
                                         stdout=subprocess.PIPE).stdout
                tarfile.open(fileobj=io.BytesIO(archive)).extractall(partial, filter='data')
            partial.rename(self.src)

    def make(self, *args):
        # Flags exported by an outer make or shell must not reach only one of the builds.
        env = {k: v for k, v in os.environ.items()
               if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'CFLAGS', 'CXXFLAGS', 'CPPFLAGS', 'LDFLAGS')}
        done = subprocess.run(('make', '-C', str(self.src), *args), env=env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if done.returncode:
            sys.exit(f'Building {self.label} failed\n{done.stdout[-3000:]}')
        return done.stdout

    def flags(self):
        """The flags this ref compiles its frame renderer with, taken from its own Makefile."""
        lines = self.make('-nB', 'all').replace('\\\n', ' ').splitlines()
        for source in ('src/render.cpp', 'wallpaper.cpp', 'pond.cpp'):
            for line in lines:
                if f' {source} ' in line:
                    # The shell expands any $(pkg-config ...) the way make would.
                    words = run('sh', '-c', f"printf '%s\\n' {line}", cwd=self.src).split('\n')
                    return [w for w in words[1:] if w.startswith(('-O', '-f', '-m', '-std', '-D', '-I/', '-l', '-W'))
                            and not w.startswith('-Wl,')]
        sys.exit(f'No renderer in the Makefile of {self.label}')

    def info(self):
        return {'ref': self.ref, 'label': self.label, 'commit': self.commit, 'uncommitted': self.dirty,
                'key': self.key, 'flags': ' '.join(self.flags())}


# --- Measuring ---


class measuring:
    """Only one benchmark at a time. Symlink the lock to share it with other projects."""

    def __enter__(self):
        CACHE.mkdir(parents=True, exist_ok=True)
        self.file = open(CACHE / 'lock', 'a')
        self.acquire()
        return self

    def __exit__(self, *_):
        self.file.close()

    def acquire(self):
        try:
            fcntl.flock(self.file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            log('Waiting for another benchmark to finish')
            fcntl.flock(self.file, fcntl.LOCK_EX)
        self.since = time.monotonic()

    def between_rounds(self):
        """Let others in after a minute. A round is never split, so its pairs stay together."""
        if time.monotonic() - self.since > 60:
            fcntl.flock(self.file, fcntl.LOCK_UN)
            time.sleep(.5)
            self.acquire()


def quiet_cpu():
    """The logical CPU whose physical core did least over the last tenth of a second."""
    def busy():
        result = {}
        for line in Path('/proc/stat').read_text().splitlines():
            name, *fields = line.split()
            if name[:3] == 'cpu' and name != 'cpu':
                ticks = list(map(int, fields))
                result[int(name[3:])] = sum(ticks[:8]) - ticks[3] - ticks[4]
        return result
    before = busy()
    time.sleep(.1)
    used = {cpu: ticks - before.get(cpu, 0) for cpu, ticks in busy().items()}
    allowed = os.sched_getaffinity(0)

    def core(cpu):
        text = read(f'/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list', str(cpu))
        return sum(used.get(int(c), 0) for part in text.split(',') for c in part.split('-'))
    return min(allowed, key=lambda cpu: (core(cpu), used[cpu], -cpu))


# --- Statistics ---


def percentile(values, share):
    values = sorted(values)
    position = (len(values) - 1) * share
    low = int(position)
    high = min(low + 1, len(values) - 1)
    return values[low] + (values[high] - values[low]) * (position - low)


def spread(values):
    return {'median': median(values), 'min': min(values), 'max': max(values)}


def difference(before, after, comparisons=1):
    """Median paired change, and a range for the true median from an order-statistic (sign) test.

    One run makes many comparisons, and at 99% each some would look like changes by luck. So
    the range is widened until all of them hold together at least 99% of the time.
    It assumes nothing about the shape of the noise.
    """
    changes = sorted(b / a - 1 for a, b in zip(before, after))
    n = len(changes)

    def miss(trim):
        return comparisons * 2 * sum(comb(n, i) for i in range(trim + 1)) / 2**n
    trim = 0
    while miss(trim + 1) <= .01:
        trim += 1
    low, high = changes[trim], changes[n - 1 - trim]
    return {'median': median(changes), 'low': low, 'high': high, 'pairs': n, 'comparisons': comparisons,
            'confidence': 1 - miss(trim), 'beyond_noise': low > 0 or high < 0}


# --- Environment ---


def on_ac(folder='/sys/class/power_supply'):
    """True on mains, False on battery, None without a battery."""
    states = [read(p / 'status', '') for p in sorted(Path(folder).glob('*'))
              if read(p / 'type') == 'Battery' and read(p / 'scope') != 'Device']
    return None if not states else 'Discharging' not in states


def cgroup():
    """CPU limits that apply to this process. Being throttled would spoil a measurement."""
    path = Path('/sys/fs/cgroup') / read('/proc/self/cgroup', '0::/').split('::')[-1].lstrip('/')
    chain = []
    while path != Path('/sys/fs/cgroup') and path.is_dir():
        stat = dict(line.split() for line in read(path / 'cpu.stat', '').splitlines())
        chain.append({'cpu.max': read(path / 'cpu.max'), 'cpu.weight': read(path / 'cpu.weight'),
                      'nr_throttled': int(stat.get('nr_throttled', 0))})
        path = path.parent
    return {'quota': any((c['cpu.max'] or 'max').split()[0] != 'max' for c in chain),
            'nr_throttled': sum(c['nr_throttled'] for c in chain),
            'weights': [c['cpu.weight'] for c in chain]}


def conditions():
    memory = dict(line.split(':') for line in read('/proc/meminfo', '').splitlines())
    return {'time': datetime.now(timezone.utc).isoformat(timespec='seconds'),
            'load': list(os.getloadavg()), 'on_ac': on_ac(),
            'available_mb': int(memory['MemAvailable'].split()[0]) // 1024,
            'gpu_busy_percent': [int(v) for p in sorted(Path('/sys/class/drm').glob('card*/device/gpu_busy_percent'))
                                 if (v := read(p))],
            'cgroup': cgroup()}


def machine():
    cpu = next((line.split(':')[1].strip() for line in read('/proc/cpuinfo', '').splitlines()
                if line.startswith('model name')), platform.machine())
    freq = '/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor'
    return {'cpu': cpu, 'threads': os.cpu_count(), 'kernel': platform.release(),
            'compiler': run('g++', '--version').splitlines()[0], 'python': platform.python_version(),
            'governor': read(freq), 'boost': read('/sys/devices/system/cpu/cpufreq/boost')}


def report(kind, before, builds, **content):
    return {'kind': kind, 'command': shlex.join(['python3', f'bench/{Path(sys.argv[0]).name}', *sys.argv[1:]]),
            'harness': git('rev-parse', 'HEAD'), 'harness_uncommitted': bool(git('status', '--porcelain', '--', 'bench')),
            'machine': machine(), 'before': before, 'after': conditions(),
            'builds': [b.info() for b in builds], **content}


def save(result, name, out):
    """Keep every run in the cache. Only an explicit --out writes into the repository."""
    if not out:
        folder = CACHE / 'results'
        folder.mkdir(parents=True, exist_ok=True)
        out = folder / f'{name}-{time.strftime("%Y%m%d-%H%M%S")}.json'
    out = Path(out)
    out.write_text(json.dumps(result, indent=1) + '\n')
    log(f'Wrote {out}')


# --- Counters of another process ---


class PerfAttr(ctypes.Structure):
    _fields_ = [('type', ctypes.c_uint32), ('size', ctypes.c_uint32), ('config', ctypes.c_uint64),
                ('period', ctypes.c_uint64), ('sample_type', ctypes.c_uint64), ('read_format', ctypes.c_uint64),
                ('flags', ctypes.c_uint64), ('rest', ctypes.c_uint8 * 80)]


PERF_OPEN = {'x86_64': 298, 'aarch64': 241}.get(platform.machine())


class Instructions:
    """User-space instructions of a running process. Barely moves when the machine is busy."""

    def __init__(self, pid):
        self.fds = []
        libc = ctypes.CDLL(None, use_errno=True)
        inherit, exclude_kernel, exclude_hv = 1 << 1, 1 << 5, 1 << 6
        attr = PerfAttr(size=ctypes.sizeof(PerfAttr), config=1, flags=inherit | exclude_kernel | exclude_hv)
        for task in Path(f'/proc/{pid}/task').iterdir():
            fd = libc.syscall(PERF_OPEN, ctypes.byref(attr), int(task.name), -1, -1, 0) if PERF_OPEN else -1
            if fd < 0:
                self.close()
                return
            self.fds.append(fd)

    def read(self):
        return sum(int.from_bytes(os.read(fd, 8), sys.byteorder) for fd in self.fds) if self.fds else None

    def close(self):
        for fd in self.fds:
            os.close(fd)
        self.fds = []


def cpu_ns(pid):
    """CPU time of a whole process, including threads that have already exited."""
    return time.clock_gettime_ns((~pid << 3) | 2)


def task_totals(pid):
    totals = {'voluntary': 0, 'involuntary': 0, 'wait_ns': 0}
    for task in Path(f'/proc/{pid}/task').iterdir():
        status = read(task / 'status', '')
        for line in status.splitlines():
            if line.startswith('voluntary_ctxt_switches'):
                totals['voluntary'] += int(line.split()[1])
            elif line.startswith('nonvoluntary_ctxt_switches'):
                totals['involuntary'] += int(line.split()[1])
        totals['wait_ns'] += int(read(task / 'schedstat', '0 0 0').split()[1])
    return totals


def gpu_ns(pid):
    """GPU engine time per DRM client. Fails loudly if the kernel hides it, rather than reading 0."""
    clients = {}
    for entry in Path(f'/proc/{pid}/fdinfo').iterdir():  # PermissionError for a process with capabilities
        fields = {}
        for line in read(entry, '').splitlines():
            key, _, value = line.partition(':')
            fields[key] = value.split()
        if 'drm-client-id' in fields:
            clients[(fields.get('drm-pdev', [''])[0], fields['drm-client-id'][0])] = sum(
                int(v[0]) for k, v in fields.items() if k.startswith('drm-engine-') and len(v) == 2 and v[1] == 'ns')
    return sum(clients.values())


def memory_kb(pid, skip):
    """Rss, Pss and swapped Pss, leaving out mappings that belong to the benchmark."""
    totals = {'Rss': 0, 'Pss': 0, 'SwapPss': 0}
    counted = True
    for line in Path(f'/proc/{pid}/smaps').read_text().splitlines():
        words = line.split()
        if not words[0].endswith(':'):
            counted = not any(s in line for s in skip)
        elif counted and words[0][:-1] in totals:
            totals[words[0][:-1]] += int(words[1])
    return totals
