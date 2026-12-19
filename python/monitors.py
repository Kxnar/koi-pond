"""Settings window notifications. The wallpaper runs independently in C++."""

import gi
import pyudev
from pond import SETTINGS, THEMES

gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, Gio, GLib, Gtk

__all__ = ['GLib', 'Gdk', 'Gio', 'Gtk', 'watch_files', 'watch_power']


def watch_power(callback):
    monitor = pyudev.Monitor.from_netlink(pyudev.Context())
    monitor.filter_by('power_supply')
    monitor.start()

    def changed(fd, condition):
        while monitor.poll(timeout=0) is not None:
            pass
        callback()
        return True

    GLib.io_add_watch(monitor.fileno(), GLib.PRIORITY_DEFAULT, GLib.IO_IN, changed)
    return monitor


def watch_files(callback):
    monitors = []
    pending = 0

    def reload():
        nonlocal pending
        pending = 0
        callback()
        return False

    def changed(monitor, file, other, event):
        nonlocal pending
        for target in (file, other):
            if target and (
                target.get_basename() in ('current', SETTINGS.name) or target.get_basename().endswith('.toml')
            ):
                if pending:
                    GLib.source_remove(pending)
                pending = GLib.timeout_add(100, reload)
                break

    for path in (SETTINGS.parent, THEMES, THEMES / 'palettes'):
        monitor = Gio.File.new_for_path(str(path)).monitor_directory(Gio.FileMonitorFlags.WATCH_MOVES, None)
        monitor.connect('changed', changed)
        monitors.append(monitor)
    return monitors
