"""Compare two libpond builds on the same 1080p scene, alternating the run order."""

import argparse
import ctypes as ct
import hashlib
import time
import tomllib
from pathlib import Path
from statistics import median

WIDTH, HEIGHT = 1920, 1080
FRAMES = 240


def load(path):
    print(path, hashlib.sha256(path.read_bytes()).hexdigest())
    lib = ct.CDLL(str(path.resolve()))
    lib.pond_new.argtypes = (ct.c_int, ct.c_int)
    lib.pond_new.restype = ct.c_void_p
    lib.pond_weather.argtypes = (ct.c_void_p, ct.c_char_p, ct.c_double)
    lib.pond_render.argtypes = (ct.c_void_p, ct.c_double, ct.c_void_p, ct.c_void_p)
    lib.pond_free.argtypes = (ct.c_void_p,)
    lib.pond_weather.restype = lib.pond_render.restype = lib.pond_free.restype = None
    return lib


def trial(lib, mode, colors, start):
    pixels = (ct.c_uint32 * (WIDTH * HEIGHT))()
    pond = lib.pond_new(WIDTH, HEIGHT)
    try:
        lib.pond_weather(pond, mode.encode(), 1.0)
        for frame in range(start - 30, start):
            lib.pond_render(pond, frame / 30, colors, pixels)
        begin = time.process_time_ns()
        for frame in range(start, start + FRAMES):
            lib.pond_render(pond, frame / 30, colors, pixels)
        elapsed = time.process_time_ns() - begin
        return elapsed / FRAMES / 1000, hashlib.sha256(pixels).digest()
    finally:
        lib.pond_free(pond)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    args = parser.parse_args()
    libs = [load(args.baseline), load(args.candidate)]
    palette = tomllib.loads(Path('pond.toml').read_text())['reference']
    colors = (ct.c_uint32 * len(palette))(*(int(value[1:], 16) for value in palette.values()))
    print('Median CPU microseconds per frame (baseline, candidate)')
    for mode in ('clear', 'rain', 'snow', 'breeze'):
        samples = [[], []]
        for run in range(8):
            hashes = set()
            for index in (run % 2, 1 - run % 2):
                cost, digest = trial(libs[index], mode, colors, 30 + run * FRAMES)
                samples[index].append(cost)
                hashes.add(digest)
            if len(hashes) != 1:
                raise SystemExit(f'Frame mismatch in {mode}, run {run + 1}')
        before, after = map(median, samples)
        print(f'{mode:8} {before:8.1f} {after:8.1f}  {after / before - 1:+.1%}', flush=True)


if __name__ == '__main__':
    main()
