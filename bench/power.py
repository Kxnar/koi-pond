"""Used by power.sh. Power is what the battery gauge reports for the whole laptop."""

import argparse
import signal
import sys
import time
from pathlib import Path
from statistics import mean

import common
from common import log
from live import Sway, Wallpaper, prepare

REAL = '/sys/class/power_supply'
VARIANTS = ('shm=work,KOI_RENDERER=cpu,KOI_BUFFERS=shm', 'vulkan=work,KOI_RENDERER=vulkan')


def battery(folder):
    """The battery that is powering this laptop, or exit with the reason there is none."""
    found = [p for p in sorted(Path(folder).glob('*'))
             if common.read(p / 'type') == 'Battery' and common.read(p / 'scope') != 'Device']
    if not found:
        sys.exit(f'No battery in {folder}, so there is nothing to measure.')
    for supply in found:
        if common.read(supply / 'status') == 'Discharging' and watts(supply):
            return supply
    status = ', '.join(f'{p.name} is {common.read(p / "status")}' for p in found)
    sys.exit(f'Refusing to measure on mains power ({status}). Unplug the charger and run this again.')


def watts(supply):
    """Watts leaving the battery, from power_now or from current and voltage. All are in micro-units."""
    if power := common.read(supply / 'power_now'):
        return abs(int(power)) / 1e6
    current, voltage = common.read(supply / 'current_now'), common.read(supply / 'voltage_now')
    return abs(int(current)) * int(voltage) / 1e12 if current and voltage else None


def ppt(folder):
    """The amdgpu sensor. On an APU it covers the whole chip, not just the GPU."""
    for sensor in Path(folder).glob('hwmon*'):
        if common.read(sensor / 'name') == 'amdgpu':
            for name in ('power1_average', 'power1_input'):
                if value := common.read(sensor / name):
                    return int(value) / 1e6
    return None


def sample(args, seconds):
    draws, chip = [], []
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        # The gauge reading is only meaningful while discharging, so check every time.
        draws.append(watts(battery(args.supply)))
        if (value := ppt(args.hwmon)) is not None:
            chip.append(value)
        time.sleep(.5)
    changes = 1 + sum(a != b for a, b in zip(draws, draws[1:]))
    return {'battery_w': mean(draws), 'gauge_updates': changes, 'battery_samples_w': draws,
            'chip_w': mean(chip) if chip else None, 'chip_samples_w': chip}


def main():
    parser = argparse.ArgumentParser(prog='bench/power.sh', description=__doc__)
    parser.add_argument('variants', nargs='*', default=VARIANTS, help='as for live.py. The first is also paused')
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--seconds', type=float, default=30, help='length of each window')
    parser.add_argument('--settle', type=float, default=15, help='wait after each change, for the gauge to catch up')
    parser.add_argument('--supply', default=REAL, help='another power supply folder, to test this script')
    parser.add_argument('--hwmon', default='/sys/class/hwmon', help='another sensor folder, to test this script')
    parser.add_argument('--out', help='write the JSON here instead of the cache')
    args = parser.parse_args()
    battery(args.supply)  # Refuse before building anything
    real = Path(args.supply).resolve() == Path(REAL).resolve()
    if not real:
        log('NOT A MEASUREMENT: reading a fake power supply folder')
    signal.signal(signal.SIGTERM, lambda *_: sys.exit('Stopped'))
    variants = prepare(args.variants)
    states = [('paused', variants[0])] + [(v.name, v) for v in variants]
    windows = {name: [] for name, _ in states}

    with common.measuring() as lock:
        before = common.conditions()
        # The wallpaper freezes on battery. Sway() points this private copy at an empty
        # power supply folder instead, which it reads as mains power.
        sway = Sway()
        try:
            for r in range(args.rounds):
                lock.between_rounds()
                for state, variant in states if r % 2 == 0 else reversed(states):
                    wallpaper = Wallpaper(sway, variant, trace=False)
                    if state == 'paused':
                        wallpaper.pause()
                    else:
                        time.sleep(1)
                        wallpaper.buffers()  # Stop if it fell back to another path
                    time.sleep(args.settle)
                    windows[state].append(sample(args, args.seconds))
                    wallpaper.stop()
                    log(f'round {r + 1} of {args.rounds}, {state}: {windows[state][-1]["battery_w"]:.2f} W')
        finally:
            sway.close()
        full = common.report('power' if real else 'power-simulated', before,
                             list({v.build.key: v.build for v in variants}.values()),
                             variants=list(args.variants), renderer=sway.renderer, windows=windows)

    print('\nWhole-laptop battery draw, mean of each window')
    paused = [w['battery_w'] for w in windows['paused']]
    full['summary'] = {}
    for state in windows:
        draws = [w['battery_w'] for w in windows[state]]
        extra = [a - b for a, b in zip(draws, paused)]
        chip = [w['chip_w'] for w in windows[state] if w['chip_w'] is not None]
        full['summary'][state] = {'battery_w': common.spread(draws), 'above_paused_w': common.spread(extra),
                                  'chip_w': common.spread(chip) if chip else None}
        line = full['summary'][state]
        print(f'  {state:12}{line["battery_w"]["median"]:7.2f} W [{min(draws):.2f} to {max(draws):.2f}]'
              f'   above paused {line["above_paused_w"]["median"]:+.2f} W [{min(extra):+.2f} to {max(extra):+.2f}]'
              + (f'   chip {line["chip_w"]["median"]:.2f} W' if chip else ''))
    slowest = min(w['gauge_updates'] for state in windows for w in windows[state])
    if slowest < 5:
        print(f'  The gauge changed only {slowest} times in one window. Use --seconds 90 for a reliable figure.')
    common.save(full, full['kind'], args.out)


if __name__ == '__main__':
    main()
