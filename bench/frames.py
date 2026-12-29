#!/usr/bin/env python3
"""Compare the CPU cost of a frame between two refs, on the path the wallpaper uses.

Both builds draw the same frames, alternating in ABBA order on the quietest CPU core.
The run fails if any pixel differs, or if the candidate reports too little damage. Pass
--allow-different to compare such builds anyway.
"""

import argparse
import hashlib
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from statistics import mean, median

import common
from common import BENCH, WORK, Build, log

SCENES = ('clear', 'rain', 'snow', 'breeze', 'effects')
SEGMENTS = 5
TIMED = ('p50_us', 'p95_us', 'p99_us', 'mean_us', 'instructions', 'cycles')
# Only these get a verdict. The rest depend on a few slow frames, or follow from these.
JUDGED = ('p50_us', 'instructions')


def compile_driver(build):
    source = BENCH / 'frames.cpp'
    flags = build.flags()
    version = hashlib.sha256(source.read_bytes() + ' '.join(flags).encode()).hexdigest()[:12]
    binary = build.dir / f'frames-{version}'
    if not binary.exists():
        log(f'Building the frame driver for {build.label}')
        libraries = [f for f in flags if f.startswith('-l')]
        options = [f for f in flags if not f.startswith('-l')]
        done = subprocess.run(['g++', *options, f'-I{build.src}/include', f'-I{build.src}', str(source),
                               '-o', f'{binary}.new', *libraries, '-ldl'], text=True, stderr=subprocess.PIPE)
        if done.returncode:
            sys.exit(f'{build.label} has no damage-tracked renderer this driver can call. '
                     f'Adapt draw() in bench/frames.cpp, or use live.py.\n{done.stderr[:2000]}')
        shutil.move(f'{binary}.new', binary)
    return binary


def drive(binary, mode, scene, buffers, frames, size, cpu=-1):
    done = subprocess.run([binary, mode, scene, str(buffers), str(SEGMENTS), str(frames), str(cpu), *map(str, size)],
                          text=True, stdout=subprocess.PIPE)
    if done.returncode:
        sys.exit(f'{binary} cannot draw the {scene} scene (exit {done.returncode})')
    return [line.split() for line in done.stdout.splitlines()]


def check(binary, scene, buffers, frames, size):
    rows = drive(binary, 'check', scene, buffers, frames, size)
    pixels = size[0] * size[1]
    area, union, rects, cells, stale = ([int(row[i]) for row in rows] for i in range(1, 6))
    return [row[0] for row in rows], {
        'damage_sum_share': mean(area) / pixels, 'damage_union_share': mean(union) / pixels,
        'rectangles': mean(rects), 'changed_cells': mean(cells),
        'stale_pixels': mean(stale), 'frames_with_stale_pixels': sum(s > 0 for s in stale), 'frames': len(rows)}


def measure(binary, scene, buffers, frames, cpu, size):
    times, instructions, cycles = [], 0, 0
    for *row, ins, cyc in drive(binary, 'time', scene, buffers, frames, size, cpu):
        times += [int(v) / 1000 for v in row]
        instructions += int(ins)
        cycles += int(cyc)
    return {'p50_us': median(times), 'p95_us': common.percentile(times, .95), 'p99_us': common.percentile(times, .99),
            'mean_us': mean(times), 'instructions': instructions / len(times) or None,
            'cycles': cycles / len(times) or None, 'cpu': cpu}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('baseline', nargs='?', default=common.BASE)
    parser.add_argument('candidate', nargs='?', default=WORK, help='a git ref, or "work" for the working tree')
    common.add_size_option(parser)
    parser.add_argument('--scenes', default=','.join(SCENES))
    parser.add_argument('--buffers', default='1,2', help='buffers the frames alternate between')
    parser.add_argument('--rounds', type=int, default=18)
    parser.add_argument('--frames', type=int, default=25, help='frames in each of the five segments')
    parser.add_argument('--long', action='store_true', help='40 rounds of 60-frame segments, about four minutes')
    parser.add_argument('--allow-different', action='store_true', help='compare builds that draw different pixels')
    parser.add_argument('--out', help='write the JSON here instead of the cache')
    args = parser.parse_args()
    if args.long:
        args.rounds, args.frames = 40, 60
    if args.frames < 1 or args.rounds < 1:
        parser.error('Frames and rounds must be positive.')
    scenes = args.scenes.split(',')
    cases = [(s, b) for b in map(int, args.buffers.split(',')) for s in scenes]
    comparisons = len(cases) * len(JUDGED)
    if comparisons * 2 / 2**args.rounds > .01:
        parser.error('Too few rounds to tell a change from noise. Try the default of 18.')
    builds = [Build(args.baseline), Build(args.candidate)]
    binaries = [compile_driver(b) for b in builds]

    # Untimed. The two builds draw every timed frame, and must agree on all of them.
    log('Checking pixels and damage')
    # Each check keeps several output-sized buffers, even at 4K.
    with ThreadPoolExecutor(2) as pool:
        jobs = {(case, i): pool.submit(check, binaries[i], *case, args.frames, args.size) for case in cases
                for i in ((0, 1) if binaries[0] != binaries[1] else (0,))}
        checks = {key: job.result() for key, job in jobs.items()}
    results = []
    for case in cases:
        sides = [checks[case, 0], checks.get((case, 1), checks[case, 0])]
        if any(len(hashes) != args.frames * SEGMENTS for hashes, _ in sides):
            sys.exit(f'Incomplete frame check for {case}')
        different = sum(a != b for a, b in zip(sides[0][0], sides[1][0]))
        if different and not args.allow_different:
            sys.exit(f'DIFFERENT PIXELS: {different} of {len(sides[0][0])} frames in {case[0]} with {case[1]} '
                     f'buffer(s). Pass --allow-different if that is intended.')
        # Reporting too little damage would look like a speedup.
        stale = [s[1]['stale_pixels'] for s in sides]
        if stale[1] > stale[0] and not args.allow_different:
            sys.exit(f'MISSING DAMAGE: the candidate leaves {stale[1]:.1f} pixels out of date per frame in {case[0]} '
                     f'with {case[1]} buffer(s), against {stale[0]:.1f}.')
        results.append({'scene': case[0], 'buffers': case[1], 'different_frames': different,
                        'damage': [s[1] for s in sides], 'rounds': [[], []]})

    with common.measuring() as lock:
        before = common.conditions()
        log(f'Measuring with load average {before["load"][0]:.1f}')
        for r in range(args.rounds):
            lock.between_rounds()
            cpu = common.quiet_cpu()
            for result in results:
                for i in ((0, 1) if r % 2 == 0 else (1, 0)):
                    result['rounds'][i].append(
                        measure(binaries[i], result['scene'], result['buffers'], args.frames, cpu, args.size))
        full = common.report('frames', before, builds, size=args.size, frames_per_round=SEGMENTS * args.frames,
                             results=results)

    for result in results:
        sides = result['rounds']
        result['summary'] = {}
        for key in TIMED:
            columns = [[r[key] for r in side] for side in sides]
            if None not in columns[0] + columns[1]:
                result['summary'][key] = {'baseline': common.spread(columns[0]), 'candidate': common.spread(columns[1]),
                                          'change': common.difference(*columns, comparisons)}
    print_table(full)
    common.save(full, f'frames-{builds[0].key}-{builds[1].key}', args.out)


def print_table(full):
    a, b = (build['label'] for build in full['builds'])
    print(f'\n{a} -> {b}, median over rounds. With 99% confidence, every p50 and instructions range holds the true change.')
    for result in full['results']:
        first, second = result['damage']
        print(f'\n{result["scene"]}, {result["buffers"]} buffer(s)'
              + (f', {result["different_frames"]} frames differ' if result['different_frames'] else ''))
        for key, value in result['summary'].items():
            change = value['change']
            low, high = value['baseline']['min'], value['baseline']['max']
            verdict = '' if key not in JUDGED else ' CHANGED' if change['beyond_noise'] else ' within noise'
            digits = 0 if key in ('instructions', 'cycles') else 1
            print(f'  {key:13}{value["baseline"]["median"]:12.{digits}f}{value["candidate"]["median"]:12.{digits}f}'
                  f'  {change["median"]:+7.1%} [{change["low"]:+.1%}, {change["high"]:+.1%}]{verdict}'
                  f'   baseline rounds {low:.{digits}f} to {high:.{digits}f}')
        print(f'  damage {first["damage_sum_share"]:.1%} -> {second["damage_sum_share"]:.1%} summed, '
              f'{first["damage_union_share"]:.1%} -> {second["damage_union_share"]:.1%} union, '
              f'{first["rectangles"]:.1f} -> {second["rectangles"]:.1f} rectangles, '
              f'{first["changed_cells"]:.0f} -> {second["changed_cells"]:.0f} changed cells, '
              f'{first["stale_pixels"]:.1f} -> {second["stale_pixels"]:.1f} stale pixels')


if __name__ == '__main__':
    main()
