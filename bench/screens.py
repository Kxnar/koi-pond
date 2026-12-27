#!/usr/bin/env python3
"""Compare the same moments on two builds of each renderer in a private Sway."""

import argparse
import subprocess
import tempfile
import time
from pathlib import Path

from common import BASE, CACHE, ROOT, WORK
from live import Sway, Variant, Wallpaper

TIMES_MS = (0, 500, 4250, 16500, 29600, 36300, 47500, 63200)


def capture(sway, variant, folder, reference):
    clock = folder / 'time'
    clock.write_text('0\n')
    variant.env.update(LD_PRELOAD=str(folder / 'clock.so'), KOI_TEST_CLOCK=str(clock))
    wallpaper = Wallpaper(sway, variant, trace=False)
    try:
        time.sleep(1)
        print(f'{variant.build.label} using {wallpaper.buffers()}', flush=True)
        previous = None
        for ms in TIMES_MS:
            # An atomic rename would leave the clock reading the old file descriptor.
            clock.write_text(f'{ms}\n')
            time.sleep(.25)
            image = subprocess.check_output(['grim', '-t', 'ppm', '-'], env=sway.env)
            if wallpaper.process.poll() is not None or previous == image:
                raise SystemExit(f'{variant.name} stopped updating at {ms} ms')
            previous = image
            expected = folder / f'{ms}.ppm'
            if reference:
                expected.write_bytes(image)
            elif image != expected.read_bytes():
                raise SystemExit(f'{variant.name} differs at {ms} ms')
    finally:
        wallpaper.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', nargs='?', default=BASE)
    parser.add_argument('candidate', nargs='?', default=WORK)
    args = parser.parse_args()
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
        folder = Path(tmp)
        subprocess.run(['cc', '-shared', '-fPIC', '-O2', ROOT / 'tests/clock.c', '-ldl',
                        '-o', folder / 'clock.so'], check=True)
        for renderer in ('cpu', 'vulkan'):
            variants = [Variant(f'{renderer}={ref},KOI_RENDERER={renderer}')
                        for ref in (args.baseline, args.candidate)]
            sway = Sway()
            try:
                capture(sway, variants[0], folder, reference=True)
                capture(sway, variants[1], folder, reference=False)
                print(f'{renderer}: {len(TIMES_MS)} identical screens')
            finally:
                sway.close()


if __name__ == '__main__':
    main()
