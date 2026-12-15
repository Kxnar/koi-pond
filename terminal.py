#!/usr/bin/env python3
"""Play Koi Pond in the current terminal."""
import argparse
import ctypes as ct
import os
from pathlib import Path
import select
import signal
import sys
import termios
import time
import tty

if __name__ == '__main__':
    if sys.version_info < (3, 11):
        sys.exit('Koi Pond needs Python 3.11 or newer.')
    sys.dont_write_bytecode = True

from pond import Colors, SETTINGS, lib, read_config

lib.pond_terminal.argtypes = (ct.c_int, ct.c_int)
lib.pond_terminal.restype = ct.c_void_p
lib.pond_cells.argtypes = (ct.c_void_p, ct.c_double, Colors, ct.POINTER(ct.c_uint32))
lib.pond_cells.restype = None


def settings():
    path = SETTINGS if SETTINGS.exists() else Path(__file__).with_name('pond.toml')
    cfg, _, colors = read_config(path)
    weather = cfg['weather']
    mode = weather['mode']
    if mode in ('auto', 'nearby'):
        # Reuse the wallpaper's observation without starting another network client.
        runtime = Path(os.environ.get('XDG_RUNTIME_DIR', f'/run/user/{os.getuid()}'))
        mode = 'clear'
        try:
            for line in (runtime / 'koi-pond/lock.state').read_text().splitlines():
                if line.startswith('local '):
                    _, mode, _ = line.split()
        except (OSError, ValueError):
            pass
    return colors, cfg['speed'], 1 / cfg['fps'], mode.encode(), weather['density']


def color(code, rgb):
    return f'\033[{code};2;{rgb >> 16};{rgb >> 8 & 255};{rgb & 255}m'


def draw(cells, previous, cols, water):
    # Only send changed cells. Consecutive changes share a cursor move.
    output = [color(48, water), '\033[2J'] if previous is None else []
    cursor = ink = -1
    for i, cell in enumerate(cells):
        if cell == (previous[i] if previous is not None else 0):
            continue
        if i != cursor or i % cols == 0:
            output.append(f'\033[{i // cols + 1};{i % cols + 1}H')
        cursor = i + 1
        rgb = cell & 0xffffff
        if cell and rgb != ink:
            ink = rgb
            output.append(color(38, rgb))
        output.append(chr(cell >> 24) if cell else ' ')
    if output:
        sys.stdout.write(''.join(output))
        sys.stdout.flush()


def play(fd):
    colors, speed, interval, mode, density = settings()
    size = pond = previous = None
    paused = False
    elapsed = 0.
    last = time.monotonic()
    reload_at = last + 1
    try:
        while True:
            now = time.monotonic()
            if not paused:
                elapsed += (now - last) * speed
            last = now
            if now >= reload_at:
                reload_at = now + 1
                try:
                    old = bytes(colors), mode, density
                    colors, speed, interval, mode, density = settings()
                    if old != (bytes(colors), mode, density):
                        previous = None
                except (OSError, ValueError, KeyError):
                    pass  # Keep the last valid frame settings during an edit.
            cols, rows = os.get_terminal_size(sys.stdout.fileno())
            cols, rows = cols or 80, rows or 24
            if size != (cols, rows):
                size = cols, rows
                old_pond, pond = pond, lib.pond_terminal(cols, rows)
                lib.pond_free(old_pond)
                buffer = (ct.c_uint32 * (cols * rows))()
                previous = None
            if previous is None:
                lib.pond_weather(pond, mode, density)
            if not paused or previous is None:
                lib.pond_cells(pond, elapsed, colors, buffer)
                cells = buffer[:]
                draw(cells, previous, cols, colors[0])
                previous = cells
            delay = .1 if paused else max(0., now + interval - time.monotonic())
            if select.select([fd], [], [], delay)[0]:
                keys = os.read(fd, 64)
                if not keys or any(key in keys for key in b'qQ'):
                    return
                if b' ' in keys:
                    paused = not paused
    finally:
        lib.pond_free(pond)


def run():
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        sys.exit('Koi Pond needs an interactive terminal.')
    fd = sys.stdin.fileno()
    saved = termios.tcgetattr(fd)
    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGTSTP):
        signal.signal(sig, signal.default_int_handler)
    try:
        tty.setcbreak(fd)
        sys.stdout.write('\033[?1049h\033[?25l\033[0m')
        sys.stdout.flush()
        play(fd)
    except KeyboardInterrupt:
        pass
    finally:
        termios.tcsetattr(fd, termios.TCSANOW, saved)
        sys.stdout.write('\033[0m\033[?25h\033[?1049l')
        sys.stdout.flush()


if __name__ == '__main__':
    argparse.ArgumentParser(
        description='Play Koi Pond in a truecolour terminal. Space pauses or resumes, q quits.'
    ).parse_args()
    try:
        run()
    except (OSError, KeyError, ValueError) as error:
        sys.exit(f'Koi Pond: {error}')
