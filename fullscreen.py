"""Pause the desktop pond on outputs showing a true Hyprland fullscreen window."""
import json
import os
from pathlib import Path
import socket
from gi.repository import GLib


def ipc_dir():
    signature = os.environ.get('HYPRLAND_INSTANCE_SIGNATURE')
    if signature:
        return Path(os.environ['XDG_RUNTIME_DIR']) / 'hypr' / signature


def covered_outputs():
    root = ipc_dir()
    if not root:
        return set()
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(.3)
        sock.connect(str(root / '.socket.sock'))
        sock.sendall(b'[[BATCH]]j/monitors;j/clients')
        data = bytearray()
        while chunk := sock.recv(65536):
            data.extend(chunk)
    monitors, clients = map(json.loads, data.split(b'\n\n\n', 1))
    # Internal fullscreen mode 2 hides the desktop. Mode 1 is maximised.
    spaces = {c['workspace']['name'] for c in clients
              if c['mapped'] and not c['hidden'] and c['fullscreen'] == 2}
    return {(m['x'], m['y']) for m in monitors
            if m['activeWorkspace']['name'] in spaces or m['specialWorkspace']['name'] in spaces}


class Fullscreen:
    def __init__(self, changed):
        self.changed = changed
        self.covered = set()
        self.pending = 0
        self.root = ipc_dir()
        if self.root and self.root.is_dir():
            self.connect()

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX)
        try:
            self.sock.connect(str(self.root / '.socket2.sock'))
        except OSError:
            self.sock.close()
            GLib.timeout_add_seconds(2, self.connect)
            return False
        GLib.io_add_watch(self.sock.fileno(), GLib.PRIORITY_DEFAULT,
                          GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, self.event)
        self.request()
        return False

    def event(self, fd, condition):
        try:
            data = self.sock.recv(65536) if condition & GLib.IO_IN else b''
        except OSError:
            data = b''
        if not data:
            self.sock.close()
            GLib.timeout_add_seconds(1, self.connect)
            return False
        if any(line.startswith((b'fullscreen', b'workspace', b'activespecial', b'monitor',
                                b'openwindow', b'closewindow', b'movewindow', b'moveworkspace',
                                b'configreloaded', b'swapactiveworkspaces')) for line in data.splitlines()):
            self.request()
        return True

    def request(self):
        if not self.pending:
            self.pending = GLib.timeout_add(50, self.refresh)

    def refresh(self):
        self.pending = 0
        try:
            outputs = covered_outputs()
        except (OSError, ValueError, KeyError, TypeError):
            self.pending = GLib.timeout_add_seconds(2, self.refresh)
            return False
        if outputs != self.covered:
            self.covered = outputs
            self.changed()
        return False

    def visible(self, monitor):
        rect = monitor.get_geometry()
        return (rect.x, rect.y) not in self.covered
