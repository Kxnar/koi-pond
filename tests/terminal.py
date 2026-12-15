"""Exercise the installed terminal player in a pseudo-terminal."""

import os
import pty
import select
import subprocess
import sys
import termios
import time


def read_for(seconds):
    data = bytearray()
    end = time.monotonic() + seconds
    while select.select([master], [], [], max(0, end - time.monotonic()))[0]:
        data.extend(os.read(master, 65536))
    return data


master, slave = pty.openpty()
termios.tcsetwinsize(slave, (24, 80))
saved = termios.tcgetattr(slave)
player = subprocess.Popen(sys.argv[1:], stdin=slave, stdout=slave)
try:
    assert select.select([master], [], [], 5)[0]
    frame = read_for(0.2)
    assert b'\033[?1049h' in frame and b'\033[38;2;' in frame
    assert b'\033[' in read_for(0.2)
    os.write(master, b' ')
    read_for(0.2)
    assert not read_for(0.2)
    termios.tcsetwinsize(slave, (32, 100))
    assert b'\033[2J' in read_for(0.4)
    os.write(master, b' ')
    assert read_for(0.2)
    os.write(master, b'q')
    assert b'\033[?25h\033[?1049l' in read_for(0.3)
    assert player.wait(timeout=2) == 0
    assert termios.tcgetattr(slave) == saved
finally:
    if player.poll() is None:
        player.kill()
        player.wait()
    os.close(master)
    os.close(slave)
