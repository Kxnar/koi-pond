#!/usr/bin/python3
import argparse
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
import subprocess
import tomllib

CONFIG = Path(os.environ.get('XDG_CONFIG_HOME', Path.home() / '.config'))
THEMES = CONFIG / 'desktop-theme'
SETTINGS = CONFIG / 'koi-pond' / 'pond.toml'
ROLES = 'water wave glint pad_dark pad rim vein violet pearl pollen ivory scarlet copper gold honey fin silk eye'.split()


def plugged_in():
    for path in Path('/sys/class/power_supply').glob('*/online'):
        try:
            if (path.parent / 'type').read_text().strip() == 'Mains' and path.read_text().strip() == '1':
                return True
        except OSError:
            continue
    return False


def edit(key, value):
    import tomlkit
    doc = tomlkit.parse(SETTINGS.read_text())
    if key in ROLES:
        overrides = doc.setdefault('overrides', tomlkit.table())
        if value is None:
            overrides.pop(key, None)
        else:
            overrides[key] = value
    elif key == 'reset':
        doc['overrides'] = tomlkit.table()
    else:
        doc[key] = value
    with NamedTemporaryFile('w', dir=SETTINGS.parent, delete=False) as temp:
        temp.write(tomlkit.dumps(doc))
    Path(temp.name).replace(SETTINGS)


def status(cfg):
    if not cfg['animate']:
        return 'Paused'
    return 'Enabled on AC' if plugged_in() else 'Still on battery · resumes on AC'


def run_settings():
    from pond import Canvas, read_config
    from wallpaper import Gtk, Gdk, GLib, watch_files, watch_power

    class Settings(Gtk.Window):
        def __init__(self):
            super().__init__(title='Koi Pond')
            self.connect('destroy', lambda *_: Gtk.main_quit())
            self.connect('key-press-event', self.keys)
            self.set_default_size(840, 800)
            scroll = Gtk.ScrolledWindow()
            self.add(scroll)
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12, margin=20,
                          halign=Gtk.Align.CENTER, valign=Gtk.Align.CENTER)
            scroll.add(box)
            top = Gtk.Box(spacing=12)
            box.add(top)
            self.title_label = Gtk.Label(xalign=0)
            top.pack_start(self.title_label, True, True, 0)
            self.mode = Gtk.ComboBoxText()
            for key, name in [('auto', 'Auto · follow theme'), ('desktop', 'Desktop colours'), ('reference', 'Original pond')]:
                self.mode.append(key, name)
            self.mode.connect('changed', lambda w: self.change('palette', w.get_active_id()))
            top.add(self.mode)
            self.motion = Gtk.ToggleButton(label='Animate on AC')
            self.motion.connect('toggled', lambda w: self.change('animate', w.get_active()))
            top.add(self.motion)
            self.sample = Canvas(1536, 864)
            self.preview = Gtk.DrawingArea()
            self.preview.set_size_request(768, 432)
            self.preview.set_halign(Gtk.Align.CENTER)
            self.preview.connect('draw', self.paint)
            box.add(self.preview)
            row = Gtk.Box(spacing=12)
            box.add(row)
            self.note = Gtk.Label(xalign=0)
            row.pack_start(self.note, True, True, 0)
            reset = Gtk.Button(label='Reset colours')
            reset.connect('clicked', lambda *_: self.change('reset', None))
            row.add(reset)
            grid = Gtk.Grid(column_spacing=12, row_spacing=5)
            box.add(grid)
            self.buttons = {}
            labels = ['Water', 'Ripples', 'Rings', 'Leaf shadow', 'Leaf', 'Leaf rim',
                      'Leaf veins', 'Petals', 'Petal tips', 'Pollen', 'Ivory scales', 'Red scales',
                      'Copper scales', 'Gold scales', 'Honey scales', 'Fins', 'Scale edge', 'Eyes']
            for i, role in enumerate(ROLES):
                x, y = (i // 6) * 3, i % 6
                label = Gtk.Label(label=labels[i], xalign=0, hexpand=True)
                grid.attach(label, x, y, 1, 1)
                button = Gtk.ColorButton(title=labels[i], use_alpha=False)
                button.connect('color-set', self.pick, role)
                grid.attach(button, x + 1, y, 1, 1)
                revert = Gtk.Button.new_from_icon_name('edit-undo-symbolic', Gtk.IconSize.BUTTON)
                revert.set_relief(Gtk.ReliefStyle.NONE)
                revert.set_tooltip_text('Use palette colour')
                revert.connect('clicked', lambda _, k=role: self.change(k, None))
                grid.attach(revert, x + 2, y, 1, 1)
                self.buttons[role] = button, revert
            self.watchers = watch_files(self.refresh)
            self.power = watch_power(self.refresh)
            self.refresh()

        def keys(self, widget, event):
            if event.keyval == Gdk.KEY_Escape:
                self.destroy()
                return True

        def paint(self, widget, cr):
            cr.scale(.5, .5)
            cr.set_source_surface(self.sample.image, 0, 0)
            cr.paint()
            return True

        def refresh(self):
            self.loading = True
            try:
                cfg, theme, colors = read_config()
                self.title_label.set_markup('<b>Koi Pond</b>   ·   ' + GLib.markup_escape_text(theme))
                self.mode.set_active_id(cfg['palette'])
                self.motion.set_active(cfg['animate'])
                self.note.set_text(status(cfg) + '    ·    Custom colours apply across themes')
                for role, rgb in zip(ROLES, colors):
                    button, revert = self.buttons[role]
                    color = Gdk.RGBA()
                    color.parse(f'#{rgb:06x}')
                    button.set_rgba(color)
                    button.set_tooltip_text(f'{role}   #{rgb:06x}')
                    revert.set_sensitive(role in cfg.get('overrides', {}))
                self.sample.render(0, colors)
                self.preview.queue_draw()
            except (ValueError, KeyError, TypeError, AttributeError, OSError) as error:
                self.note.set_text(str(error))
            finally:
                self.loading = False

        def change(self, key, value):
            if not self.loading:
                edit(key, value)
                self.refresh()

        def pick(self, button, role):
            c = button.get_rgba()
            self.change(role, '#' + ''.join(f'{round(v * 255):02x}' for v in (c.red, c.green, c.blue)))

    window = Settings()
    window.show_all()
    Gtk.main()


def main():
    parser = argparse.ArgumentParser(description='ASCII koi wallpaper')
    parser.add_argument('command', nargs='?', default='settings', choices=['settings', 'toggle', 'pause', 'resume', 'status'])
    parser.add_argument('--notify', action='store_true')
    args = parser.parse_args()
    if args.command == 'settings':
        run_settings()
        return
    cfg = tomllib.loads(SETTINGS.read_text())
    theme = (THEMES / 'current').read_text().strip()
    if args.command != 'status':
        cfg['animate'] = not cfg['animate'] if args.command == 'toggle' else args.command == 'resume'
        edit('animate', cfg['animate'])
    message = f"{status(cfg)} · {theme} · {cfg['palette']}"
    print(message)
    if args.notify:
        subprocess.run(['notify-send', '-t', '1700', 'Koi Pond', message])


if __name__ == '__main__':
    main()
