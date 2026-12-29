#!/usr/bin/env python3
"""Measure the running wallpaper, and the compositor drawing it, in a private headless Sway.

Each variant gets several short windows in alternating order. Nothing here touches your
own session. A variant is NAME=REF[,VARIABLE=VALUE...], where REF is a git ref, "work" for the
working tree or "base" for --base, and the variables are set for the wallpaper.
"""

import argparse
import mmap
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import common
from common import BENCH, CACHE, Build, log

# Early versions used Vulkan unless told "cpu". Later ones only do for "vulkan".
VARIANTS = ('shm-base=base,KOI_RENDERER=cpu,KOI_BUFFERS=shm', 'shm=work,KOI_RENDERER=cpu,KOI_BUFFERS=shm',
            'cpu=work,KOI_RENDERER=cpu',
            'vulkan-base=base,KOI_RENDERER=vulkan', 'vulkan=work,KOI_RENDERER=vulkan')

RECORD = struct.Struct('<qQQQII')
CAPACITY = 1 << 16
COMMIT, RELEASE = 1, 2


def wait_for(done, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if result := done():
            return result
        time.sleep(.02)
    sys.exit(f'Timed out waiting for {what}')


def trace_library(size):
    width, height = size
    source = BENCH / 'trace.c'
    library = CACHE / f'{width}x{height}' / 'koi-bench-trace.so'
    if not library.exists() or library.stat().st_mtime < source.stat().st_mtime:
        library.parent.mkdir(parents=True, exist_ok=True)
        common.run('gcc', '-O2', '-Wall', '-Wextra', '-shared', '-fPIC', f'-DWIDTH={width}', f'-DHEIGHT={height}',
                   str(source), '-o', str(library), '-ldl')
    return library


class Sway:
    """A headless Sway on the GPU, with its own runtime folder and settings."""

    def __init__(self, scanout=False, size=common.DEFAULT_SIZE):
        self.size = size
        width, height = size
        # /run/user keeps the socket path short.
        self.dir = Path(tempfile.mkdtemp(prefix='koi-bench-', dir=os.environ.get('XDG_RUNTIME_DIR')))
        self.children = []
        # Distributions give sway cap_sys_nice. The kernel then hides its fdinfo from us,
        # and its GPU time reads as nothing. A plain copy has no capabilities.
        binary = CACHE / 'sway'
        original = Path(shutil.which('sway') or sys.exit('Install sway to run this benchmark'))
        if not binary.exists() or binary.stat().st_mtime < original.stat().st_mtime:
            CACHE.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(original, binary)
            binary.chmod(0o755)
        for name in ('home', 'config/koi-pond', 'config/desktop-theme/palettes', 'supply'):
            (self.dir / name).mkdir(parents=True)
        # The first version always reads a desktop theme, even for the reference palette.
        theme = self.dir / 'config/desktop-theme'
        (theme / 'current').write_text('bench')
        roles = 'bg fg fg_muted cyan green green_bright magenta accent accent_bright'.split()
        (theme / 'palettes/bench.toml').write_text('[colors]\n' + ''.join(f'{r} = "#808080"\n' for r in roles))
        (self.dir / 'sway.conf').write_text(f'xwayland disable\noutput * mode --custom {width}x{height}@60Hz\n')
        self.env = {'PATH': os.environ['PATH'], 'HOME': str(self.dir / 'home'), 'LANG': 'C.UTF-8',
                    'XDG_RUNTIME_DIR': str(self.dir), 'XDG_CONFIG_HOME': str(self.dir / 'config'),
                    'XDG_CACHE_HOME': str(CACHE / 'shaders'), 'GDK_BACKEND': 'wayland', 'NO_AT_BRIDGE': '1',
                    # An empty folder reads as mains power, so the pond moves on battery too.
                    'KOI_POWER_SUPPLY_DIR': str(self.dir / 'supply')}
        # Alone on the screen, a full-screen surface can be shown without compositing it. On a
        # desktop with a bar or a window it can't, so by default measure that dearer case.
        composite = {} if scanout else {'WLR_SCENE_DISABLE_DIRECT_SCANOUT': '1'}
        self.log = self.dir / 'sway.log'
        self.process = self.spawn([str(binary), '-V', '-c', str(self.dir / 'sway.conf')], self.log,
                                  WLR_BACKENDS='headless', WLR_RENDERER='gles2', WLR_LIBINPUT_NO_DEVICES='1',
                                  WLR_HEADLESS_OUTPUTS='1', **composite)
        self.pid = self.process.pid
        socket = wait_for(lambda: next((p for p in self.dir.glob('wayland-*') if p.is_socket()), None), 10, 'Sway')
        self.env['WAYLAND_DISPLAY'] = socket.name
        found = re.search(r'GL renderer: (.*)', self.log.read_text())
        self.renderer = found[1].strip() if found else 'unknown'
        if re.search('llvmpipe|softpipe|swrast', self.renderer):
            sys.exit(f'Sway is drawing in software ({self.renderer}), so its cost would mean nothing')

    def spawn(self, command, output, **env):
        with open(output, 'w') as file:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=file, stderr=file,
                                       env={**self.env, **env})
        self.children.append(process)
        return process

    def stop(self, process):
        process.terminate()
        try:
            process.wait(5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        self.children.remove(process)

    def close(self):
        for process in reversed(self.children[:]):
            self.stop(process)
        shutil.rmtree(self.dir)


class Wallpaper:
    def __init__(self, sway, variant, trace=True):
        self.sway, self.variant, build = sway, variant, variant.build
        self.settings = sway.dir / 'config/koi-pond/pond.toml'
        self.text = re.sub('(?m)^palette = .*', 'palette = "reference"', (build.src / 'pond.toml').read_text())
        self.settings.write_text(self.text)
        command = [sys.executable, str(build.src / 'wallpaper.py')] if variant.python \
            else [str(build.src / 'koi-wallpaper')]
        env = dict(variant.env)
        self.trace = None
        if trace:
            file = sway.dir / 'trace'
            with open(file, 'w+b') as f:
                f.truncate(8 + CAPACITY * RECORD.size)
                self.trace = mmap.mmap(f.fileno(), 0)
            env |= {'LD_PRELOAD': str(trace_library(sway.size)), 'KOI_BENCH_TRACE': str(file)}
        self.log = sway.dir / 'wallpaper.log'
        self.process = sway.spawn(command, self.log, **env)
        self.pid = self.process.pid
        self.wait_state('swimming')

    def wait_state(self, state):
        def ready():
            if self.process.poll() is not None:
                sys.exit(f'The wallpaper stopped\n{self.log.read_text()[-2000:]}')
            lines = [line for line in self.log.read_text().splitlines() if line.endswith((' swimming', ' still'))]
            return lines and lines[-1].endswith(state)
        wait_for(ready, 20, f'the pond to be {state}\n{self.log.read_text()[-2000:]}')

    def pause(self):
        new = self.settings.with_suffix('.new')
        new.write_text(re.sub('(?m)^animate = .*', 'animate = false', self.text))
        new.rename(self.settings)
        self.wait_state('still')

    def records(self, begin, end):
        if not self.trace:
            return []
        count = struct.unpack_from('<Q', self.trace)[0]
        if count >= CAPACITY:
            sys.exit('The frame trace is full. Use shorter windows.')
        rows = (RECORD.unpack_from(self.trace, 8 + i * RECORD.size) for i in range(count))
        return [r for r in rows if begin <= r[0] < end]

    def memory(self):
        return common.memory_kb(self.pid, ('koi-bench-trace.so', str(self.sway.dir / 'trace')))

    def buffers(self):
        """Which kind of buffer the wallpaper really uses. It may have fallen back to another."""
        maps = common.read(f'/proc/{self.pid}/maps', '')
        if 'libvulkan.so' in maps:
            kind = 'vulkan'
        else:
            has_dmabuf = '/dmabuf' in maps
            if not has_dmabuf:
                try:
                    for fd in Path(f'/proc/{self.pid}/fd').iterdir():
                        try:
                            if 'dmabuf' in os.readlink(fd):
                                has_dmabuf = True
                                break
                        except OSError:
                            pass
                except OSError:
                    pass
            kind = 'dmabuf' if has_dmabuf else ('shm' if 'memfd:' in maps else 'unknown')
        if (self.variant.env.get('KOI_RENDERER') == 'vulkan') != (kind == 'vulkan'):
            sys.exit(f'{self.variant.name} is drawing through {kind} buffers')
        return kind

    def stop(self):
        self.sway.stop(self.process)


def snapshot(pid, counter):
    return {'time': time.monotonic_ns(), 'cpu_ns': common.cpu_ns(pid), 'gpu_ns': common.gpu_ns(pid),
            'instructions': counter.read(), **common.task_totals(pid)}


def usage(before, after):
    wall = after['time'] - before['time']
    delta = {k: after[k] - before[k] for k in before if before[k] is not None}
    return {'cpu_percent': 100 * delta['cpu_ns'] / wall, 'gpu_percent': 100 * delta['gpu_ns'] / wall,
            'cpu_ns': delta['cpu_ns'], 'gpu_ns': delta['gpu_ns'],
            'user_instructions': delta.get('instructions'),
            'user_instructions_per_s': delta['instructions'] * 1e9 / wall if 'instructions' in delta else None,
            'voluntary_per_s': delta['voluntary'] * 1e9 / wall, 'involuntary_per_s': delta['involuntary'] * 1e9 / wall,
            # Time spent ready to run but waiting for a CPU. It shows how crowded the machine was.
            'run_queue_percent': 100 * delta['wait_ns'] / wall}


def frame_stats(records, size):
    """Intervals between commits, damage, and how the two shared-memory buffers are used."""
    commits = [r for r in records if r[5] == COMMIT]
    if len(commits) < 3:
        return {'commits': len(commits)}
    surface = max({r[1] for r in commits}, key=[r[1] for r in commits].count)
    commits = [r for r in commits if r[1] == surface]
    gaps = [(b[0] - a[0]) / 1e6 for a, b in zip(commits, commits[1:])]
    buffers = [r[2] for r in commits]
    main = max(set(buffers), key=buffers.count)
    held, attached = [], {}
    for r in records:
        if r[5] == COMMIT and r[2]:
            attached[r[2]] = r[0]
        elif r[5] == RELEASE and r[2] in attached:
            held.append((r[0] - attached.pop(r[2])) / 1e6)
    result = {'commits': len(commits), 'fps': 1000 * len(gaps) / sum(gaps),
              'interval_ms': {n: common.percentile(gaps, s) for n, s in
                              (('p50', .5), ('p95', .95), ('p99', .99), ('max', 1))},
              'damage_share': sum(r[3] for r in commits) / len(commits) / (size[0] * size[1]),
              'rectangles': sum(r[4] for r in commits) / len(commits),
              # Shared memory has two slots. Vulkan rotates through a swapchain instead.
              'buffers_seen': len(set(buffers)),
              'other_buffer_share': sum(b != main for b in buffers) / len(buffers)}
    if held:
        result['buffer_held_ms'] = {n: common.percentile(held, s) for n, s in (('p50', .5), ('p95', .95), ('max', 1))}
    return result


def window(sway, seconds, wallpaper=None):
    """Watch the compositor, and the wallpaper if there is one, for a while."""
    pids = {'compositor': sway.pid} | ({'client': wallpaper.pid} if wallpaper else {})
    counters = {k: common.Instructions(pid) for k, pid in pids.items()}
    begin = {k: snapshot(pid, counters[k]) for k, pid in pids.items()}
    start = time.monotonic_ns()
    time.sleep(seconds)
    stop = time.monotonic_ns()
    result = {k: usage(begin[k], snapshot(pid, counters[k])) for k, pid in pids.items()}
    for counter in counters.values():
        counter.close()
    if wallpaper:
        # Reading smaps briefly blocks the process, so wait until the counters are read.
        result['client'] |= wallpaper.memory()
        frames = result['frames'] = frame_stats(wallpaper.records(start, stop), sway.size)
        if frames['commits'] >= 3:
            for side in pids:
                instructions = result[side]['user_instructions']
                if instructions is not None:
                    result[side]['user_instructions_per_frame'] = instructions / frames['commits']
                for engine in ('cpu', 'gpu'):
                    result[side][f'{engine}_us_per_frame'] = result[side][f'{engine}_ns'] / 1000 / frames['commits']
    result['compositor'] |= common.memory_kb(sway.pid, ())
    return {'seconds': (stop - start) / 1e9, 'load': os.getloadavg()[0], **result}


class Variant:
    def __init__(self, text):
        self.name, _, rest = text.partition('=')
        ref, *settings = rest.split(',')
        if not ref or not all('=' in v for v in settings):
            sys.exit(f'Expected NAME=REF[,VARIABLE=VALUE...], not {text}')
        self.env = dict(v.split('=', 1) for v in settings)
        self.build = Build(ref)
        self.python = not any((self.build.src / p).exists() for p in ('wallpaper.cpp', 'src/wallpaper.cpp'))
        self.build.make('-j2', 'libpond.so' if self.python else 'koi-wallpaper')


def prepare(texts, size=common.DEFAULT_SIZE):
    log('Building')
    trace_library(size)
    variants = [Variant(text) for text in texts]
    if len({v.name for v in variants}) < len(variants):
        sys.exit('Give every variant its own name')
    return variants


def flat(result, *keys):
    for key in keys:
        result = result.get(key) if isinstance(result, dict) else None
    return result


SUMMARY = {'client CPU us/frame': ('client', 'cpu_us_per_frame'),
           'compositor CPU us/frame': ('compositor', 'cpu_us_per_frame'),
           'client GPU us/frame': ('client', 'gpu_us_per_frame'),
           'compositor GPU us/frame': ('compositor', 'gpu_us_per_frame'),
           'client CPU %': ('client', 'cpu_percent'), 'compositor CPU %': ('compositor', 'cpu_percent'),
           'client user Minstr/frame': ('client', 'user_instructions_per_frame'),
           'compositor user Minstr/frame': ('compositor', 'user_instructions_per_frame'),
           'client user Minstr/s': ('client', 'user_instructions_per_s'),
           'compositor user Minstr/s': ('compositor', 'user_instructions_per_s'),
           'client GPU %': ('client', 'gpu_percent'), 'compositor GPU %': ('compositor', 'gpu_percent'),
           'client voluntary switches/s': ('client', 'voluntary_per_s'),
           'client involuntary switches/s': ('client', 'involuntary_per_s'),
           'compositor voluntary switches/s': ('compositor', 'voluntary_per_s'),
           'compositor involuntary switches/s': ('compositor', 'involuntary_per_s'),
           'client run queue wait %': ('client', 'run_queue_percent'),
           'client Pss MiB': ('client', 'Pss'), 'client Rss MiB': ('client', 'Rss'),
           'client swapped Pss MiB': ('client', 'SwapPss'), 'compositor Pss MiB': ('compositor', 'Pss'),
           'frames/s': ('frames', 'fps'), 'interval p50 ms': ('frames', 'interval_ms', 'p50'),
           'interval p95 ms': ('frames', 'interval_ms', 'p95'), 'interval p99 ms': ('frames', 'interval_ms', 'p99'),
           'interval max ms': ('frames', 'interval_ms', 'max'), 'damaged area %': ('frames', 'damage_share'),
           'rectangles': ('frames', 'rectangles'), 'second buffer %': ('frames', 'other_buffer_share'),
           'buffer held p50 ms': ('frames', 'buffer_held_ms', 'p50'),
           'buffer held max ms': ('frames', 'buffer_held_ms', 'max')}
SCALE = {'Minstr/frame': 1e-6, 'Minstr/s': 1e-6, 'MiB': 1 / 1024, 'area %': 100, 'buffer %': 100}


def summarise(windows):
    summary = {}
    for name, keys in SUMMARY.items():
        values = [v for w in windows if (v := flat(w, *keys)) is not None]
        if values:
            factor = next((f for suffix, f in SCALE.items() if name.endswith(suffix)), 1)
            summary[name] = common.spread([v * factor for v in values])
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('variants', nargs='*', default=VARIANTS, help=f'default: {" ".join(VARIANTS)}')
    parser.add_argument('--base', default=common.BASE)
    common.add_size_option(parser)
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--seconds', type=float, default=3, help='length of each moving window')
    parser.add_argument('--paused', type=float, default=3, help='length of the paused window in the first round')
    parser.add_argument('--long', action='store_true', help='8 rounds of 8 s, and 20 s paused. Nearly two minutes per variant')
    parser.add_argument('--scanout', action='store_true', help='let Sway show a lone wallpaper without compositing')
    parser.add_argument('--no-trace', action='store_true', help='leave out the preloaded counter, to check its cost')
    parser.add_argument('--out', help='write the JSON here instead of the cache')
    args = parser.parse_args()
    if args.long:
        args.rounds, args.seconds, args.paused = 8, 8, 20
    signal.signal(signal.SIGTERM, lambda *_: sys.exit('Stopped'))
    variants = prepare([re.sub('=base\\b', f'={args.base}', v) for v in args.variants], args.size)
    results = [{'name': v.name, 'build': v.build.label, 'env': v.env, 'moving': [], 'paused': []} for v in variants]
    idle = []

    with common.measuring() as lock:
        before = common.conditions()
        log(f'Measuring with load average {before["load"][0]:.1f}')
        sway = Sway(args.scanout, args.size)
        try:
            time.sleep(1)
            idle.append(window(sway, 2))
            for r in range(args.rounds):
                lock.between_rounds()
                order = range(len(variants))
                for i in order if r % 2 == 0 else reversed(order):
                    wallpaper = Wallpaper(sway, variants[i], trace=not args.no_trace)
                    time.sleep(1.5)
                    results[i]['buffers'] = wallpaper.buffers()
                    results[i]['moving'].append(window(sway, args.seconds, wallpaper))
                    if not args.no_trace and results[i]['moving'][-1]['frames']['commits'] < 3:
                        sys.exit('The frame counter saw no frames')
                    if r == 0:
                        wallpaper.pause()
                        time.sleep(1)
                        results[i]['paused'].append(window(sway, args.paused, wallpaper))
                    wallpaper.stop()
                    time.sleep(.3)
                idle.append(window(sway, 2))
        finally:
            sway.close()
        full = common.report('live', before, list({v.build.key: v.build for v in variants}.values()),
                             size=args.size, renderer=sway.renderer, direct_scanout=args.scanout,
                             idle_compositor=idle, results=results)
    full['idle_summary'] = summarise(idle)
    for result in results:
        result['summary'] = {state: summarise(result[state]) for state in ('moving', 'paused')}
    print_table(full)
    common.save(full, 'live', args.out)


def cell(value):
    digits = 0 if value['max'] >= 1000 else 1 if value['max'] >= 100 else 2
    return f'{value["median"]:.{digits}f} [{value["min"]:.{digits}f}-{value["max"]:.{digits}f}]'


def print_table(full):
    idle = full['idle_summary']
    print(f'\n{full["renderer"]}\nMedian [lowest-highest window]. Sway without a wallpaper: '
          f'{cell(idle["compositor CPU %"])} % CPU, {cell(idle["compositor GPU %"])} % GPU')
    for state in ('moving', 'paused'):
        results = full['results']
        print(f'\n{state:34}' + ''.join(f'{r["name"]:>24}' for r in results))
        print(f'{"":34}' + ''.join(f'{r["build"] + " " + r["buffers"]:>24}' for r in results))
        for name in SUMMARY:
            row = [r['summary'][state].get(name) for r in results]
            if any(row):
                print(f'{name:34}' + ''.join(f'{cell(v) if v else "-":>24}' for v in row))


if __name__ == '__main__':
    main()
