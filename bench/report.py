#!/usr/bin/env python3
"""Fill the tables in bench/README.md from bench/results. With --check, only compare them."""

import json
import re
import sys

from common import BENCH

README = BENCH / 'README.md'


def row(*cells):
    return '| ' + ' | '.join(map(str, cells)) + ' |'


def table(head, rows):
    return '\n'.join([row(*head), row(*['---'] * len(head)), *(row(*r) for r in rows)])


def span(value, digits=1, scale=1):
    middle, low, high = (f'{value[k] * scale:.{digits}f}' for k in ('median', 'min', 'max'))
    return middle if low == high else f'{middle} ({low} to {high})'


def change(value):
    c = value['change']
    return f'{c["median"]:+.1%} ({c["low"]:+.1%} to {c["high"]:+.1%})'


def provenance(full):
    m = full['machine']
    loads = f'{full["before"]["load"][0]:.1f} to {full["after"]["load"][0]:.1f}'
    power = {True: 'mains', False: 'battery', None: 'no battery'}[full['before']['on_ac']]
    return (f'`{full["command"]}`, {full["before"]["time"][:16].replace("T", " ")} UTC. {m["cpu"]}, Linux {m["kernel"]}, '
            f'{m["compiler"]}, governor {m["governor"]}, {power}, load average {loads}.')


def frames(full):
    names = [b['label'] for b in full['builds']]
    rows = []
    for r in full['results']:
        s = r['summary']
        rows.append((r['scene'], r['buffers'],
                     *(span(s[k]['candidate']) for k in ('p50_us', 'p95_us', 'p99_us')),
                     span(s['instructions']['candidate'], 2, 1e-6) if 'instructions' in s else '-',
                     change(s['p50_us']), change(s['instructions']) if 'instructions' in s else '-'))
    timing = table(('Scene', 'Buffers', 'p50 µs', 'p95 µs', 'p99 µs', 'User instructions, M',
                    f'p50, {names[1]} against {names[0]}', 'Instructions'), rows)
    rows = []
    for r in full['results']:
        d = r['damage'][1]
        rows.append((r['scene'], r['buffers'], f'{d["damage_union_share"]:.1%}', f'{d["damage_sum_share"]:.1%}',
                     f'{d["rectangles"]:.1f}', f'{d["changed_cells"]:.0f}',
                     f'{d["frames_with_stale_pixels"]} of {d["frames"]}'))
    damage = table(('Scene', 'Buffers', 'Damaged area', 'Sum of rectangles', 'Rectangles', 'Changed cells',
                    'Frames with stale pixels'), rows)
    return f'{timing}\n\n{damage}'


LIVE = (('client CPU %', 'Client CPU, % of a core', 2), ('compositor CPU %', 'Compositor CPU, % of a core', 2),
        ('client CPU us/frame', 'Client CPU, µs per frame', 0),
        ('compositor CPU us/frame', 'Compositor CPU, µs per frame', 0),
        ('client user Minstr/frame', 'Client user instructions, M/frame', 3),
        ('compositor user Minstr/frame', 'Compositor user instructions, M/frame', 3),
        ('client user Minstr/s', 'Client user instructions, M/s', 1),
        ('compositor user Minstr/s', 'Compositor user instructions, M/s', 1),
        ('client GPU us/frame', 'Client GPU, µs per frame', 0),
        ('compositor GPU us/frame', 'Compositor GPU, µs per frame', 0),
        ('client GPU %', 'Client GPU, % of the engine', 2), ('compositor GPU %', 'Compositor GPU, % of the engine', 2),
        ('client Pss MiB', 'Client Pss, MiB', 1), ('client Rss MiB', 'Client Rss, MiB', 1),
        ('client swapped Pss MiB', 'Client swapped out, MiB', 1), ('compositor Pss MiB', 'Compositor Pss, MiB', 1),
        ('client voluntary switches/s', 'Client voluntary switches/s', 1),
        ('client involuntary switches/s', 'Client involuntary switches/s', 1),
        ('compositor voluntary switches/s', 'Compositor voluntary switches/s', 1),
        ('compositor involuntary switches/s', 'Compositor involuntary switches/s', 1),
        ('frames/s', 'Frames/s', 2), ('interval p50 ms', 'Frame interval p50, ms', 2),
        ('interval p95 ms', 'Frame interval p95, ms', 2), ('interval p99 ms', 'Frame interval p99, ms', 2),
        ('second buffer %', 'Frames outside the main buffer, %', 1),
        ('buffer held p50 ms', 'Buffer held p50, ms', 2), ('buffer held max ms', 'Buffer held longest, ms', 2))


def live(full):
    parts = []
    for state in ('moving', 'paused'):
        results = full['results']
        rows = [(title, *(span(v, digits) if (v := r['summary'][state].get(key)) else '-' for r in results))
                for key, title, digits in LIVE if any(key in r['summary'][state] for r in results)]
        rows.insert(0, ('Build and buffers', *(f'{r["build"]}, {r["buffers"]}' for r in results)))
        parts.append(table((state.capitalize(), *(r['name'] for r in results)), rows))
    idle = full['idle_summary']
    return '\n\n'.join([parts[0], parts[1],
                        f'Sway alone, without a wallpaper: {span(idle["compositor CPU %"], 3)}% CPU and '
                        f'{span(idle["compositor GPU %"], 3)}% GPU.'])


def power(full):
    return table(('State', 'Battery, W', 'Above paused, W', 'Chip sensor, W'),
                 [(name, span(s['battery_w'], 2), span(s['above_paused_w'], 2),
                   span(s['chip_w'], 2) if s['chip_w'] else '-') for name, s in full['summary'].items()])


def fill(match):
    full = json.loads((BENCH / 'results' / match[1]).read_text())
    body = {'frames': frames, 'live': live, 'power': power}[full['kind']](full)
    return f'<!-- {match[1]} -->\n{provenance(full)}\n\n{body}\n<!-- end -->'


def main():
    old = README.read_text()
    new = re.sub(r'<!-- (\S+\.json) -->.*?<!-- end -->', fill, old, flags=re.S)
    if '--check' in sys.argv:
        sys.exit('bench/README.md is out of date. Run bench/report.py.' if new != old else 0)
    README.write_text(new)


if __name__ == '__main__':
    main()
