"""Check the installed menu opens and can edit settings with the keyboard."""
import os
import pty
import select
import subprocess
import termios
import time
import tomllib
from pathlib import Path

config = Path(os.environ['XDG_CONFIG_HOME']) / 'koi-pond/pond.toml'
master, slave = pty.openpty()
termios.tcsetwinsize(slave, (24, 80))
with subprocess.Popen(['koi-pond'], stdin=slave, stdout=slave,
                      env=dict(os.environ, TERM='xterm-256color')) as app:
    try:
        screen = bytearray()
        deadline = time.monotonic() + 5
        while b'KOI POND' not in screen:
            assert select.select([master], [], [], max(0, deadline - time.monotonic()))[0], screen
            screen.extend(os.read(master, 8192))
        os.write(master, b' q')
        assert app.wait(timeout=5) == 0
        assert tomllib.loads(config.read_text())['follow']['enabled']
    finally:
        if app.poll() is None:
            app.kill()
        os.close(master)
        os.close(slave)
