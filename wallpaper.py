#!/usr/bin/python3
import time
from pathlib import Path
import gi
gi.require_version('Gtk', '3.0')
gi.require_version('GtkLayerShell', '0.1')
from gi.repository import Gtk, Gdk, Gio, GLib, GtkLayerShell as Layer
import pyudev
import cairo
from fullscreen import Fullscreen
from lockscreen import publish
from pond import SETTINGS, THEMES, Canvas, read_config


def plugged_in():
    for path in Path('/sys/class/power_supply').glob('*/online'):
        try:
            if (path.parent/'type').read_text().strip() == 'Mains' and path.read_text().strip() == '1':
                return True
        except OSError:
            continue
    return False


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
            if target and (target.get_basename() in ('current', SETTINGS.name)
                           or target.get_basename().endswith('.toml')):
                if pending:
                    GLib.source_remove(pending)
                pending = GLib.timeout_add(100, reload)
                break

    for path in (SETTINGS.parent, THEMES, THEMES/'palettes'):
        monitor = Gio.File.new_for_path(str(path)).monitor_directory(Gio.FileMonitorFlags.WATCH_MOVES, None)
        monitor.connect('changed', changed)
        monitors.append(monitor)
    return monitors


class Surface(Gtk.Window):
    def __init__(self, monitor, scene):
        super().__init__()
        self.scene = scene
        self.size = None
        self.drawn = None
        Layer.init_for_window(self)
        Layer.set_namespace(self, 'koi-pond')
        Layer.set_layer(self, Layer.Layer.BACKGROUND)
        Layer.set_monitor(self, monitor)
        Layer.set_exclusive_zone(self, -1)
        Layer.set_keyboard_mode(self, Layer.KeyboardMode.NONE)
        for side in (Layer.Edge.BOTTOM, Layer.Edge.TOP, Layer.Edge.LEFT, Layer.Edge.RIGHT):
            Layer.set_anchor(self, side, True)
        self.connect('realize', lambda w: w.input_shape_combine_region(cairo.Region()))
        self.connect('draw', self.paint)
        self.show_all()

    def paint(self, window, cr):
        size = self.get_allocated_width(), self.get_allocated_height()
        if min(size) < 8:
            return True
        if self.size != size:
            self.size = size
            self.canvas = Canvas(*size)
            self.drawn = None
        if self.drawn != self.scene.frame:
            self.canvas.render(self.scene.elapsed, self.scene.colors, self.scene.cfg['weather'])
            self.drawn = self.scene.frame
        cr.set_source_surface(self.canvas.image)
        cr.paint()
        return True


class Wallpaper:
    def __init__(self):
        self.windows = {}
        self.elapsed = self.frame = self.timer = 0
        self.monitors = watch_files(self.reload)
        self.power = watch_power(self.update_power)
        self.ac = plugged_in()
        self.fullscreen = Fullscreen(self.schedule)
        self.reload()
        display = Gdk.Display.get_default()
        display.connect('monitor-added', self.add_monitor)
        display.connect('monitor-removed', self.remove_monitor)
        for index in range(display.get_n_monitors()):
            self.add_monitor(display, display.get_monitor(index))

    def add_monitor(self, display, monitor):
        if monitor not in self.windows:
            self.windows[monitor] = Surface(monitor, self)
            self.schedule()

    def remove_monitor(self, display, monitor):
        if view := self.windows.pop(monitor, None):
            view.destroy()
            self.schedule()

    def reload(self):
        try:
            self.cfg, self.theme, self.colors = read_config()
        except (OSError, TypeError, ValueError, KeyError, AttributeError) as error:
            if not hasattr(self, 'cfg'):
                raise
            print('Keeping last valid palette.', error, flush=True)
            return
        self.schedule()
        self.update_lock()
        self.redraw()

    def update_power(self):
        online = plugged_in()
        if online != self.ac:
            self.ac = online
            self.schedule()
            self.update_lock()

    def update_lock(self):
        try:
            publish(self)
        except (OSError, KeyError, cairo.Error) as error:
            print('Cannot update lock screen.', error, flush=True)

    def schedule(self):
        if self.timer:
            GLib.source_remove(self.timer)
            self.timer = 0
        if not self.windows:
            return
        self.exposed = [view for monitor, view in self.windows.items()
                        if self.fullscreen.visible(monitor)]
        if self.ac and self.cfg['animate'] and self.exposed:
            self.last = time.monotonic()
            self.timer = GLib.timeout_add(round(1000/self.cfg['fps']), self.tick)
        print(self.theme, self.cfg['palette'], 'AC' if self.ac else 'battery',
              'swimming' if self.timer else ('still' if self.exposed else 'fullscreen'), flush=True)

    def redraw(self, *, animation=False):
        self.frame += 1
        for view in (self.exposed if animation else self.windows.values()):
            view.queue_draw()

    def tick(self):
        now = time.monotonic()
        self.elapsed += min(.15, now-self.last)*self.cfg['speed']
        self.last = now
        self.redraw(animation=True)
        return True


if __name__ == '__main__':
    wallpaper = Wallpaper()
    Gtk.main()
