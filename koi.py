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
WEATHER = {
    'auto': 'Follow a town or city',
    'nearby': 'Approximate location via ipwho.is · VPNs may change the result.',
    'clear': 'The original pond.',
    'rain': 'Slanting rain breaks into small, expanding rings.',
    'snow': 'Flakes drift over snow-covered lilies and ice at the water’s edge.',
    'breeze': 'Autumn leaves skim across the water in gusts.',
}


# Label, key, minimum, maximum and step. Defaults come from the shipped TOML
# so the panel also works with settings from before interactions were added.
RIPPLES = [
    ('Radius (px)', 'radius', 40, 700, 5),
    ('Duration (s)', 'duration', .2, 8, .1),
    ('Brightness', 'intensity', .1, 4, .05),
]
INTERACTIONS = [
    ('follow', 'Follow cursor', [
        ('Speed (px/s)', 'speed', 60, 1000, 10),
        ('Spread (px)', 'spread', 30, 400, 5),
        ('Linger (s)', 'linger', .2, 60, .1),
    ]),
    ('chase', 'Chase fish', [
        ('Every (s)', 'interval', 2, 600, 1),
        ('Duration (s)', 'duration', 1, 60, .5),
        ('Speed (px/s)', 'speed', 60, 1000, 10),
        ('Tail gap (px)', 'gap', 0, 400, 5),
    ]),
    ('click', 'Click ripples', RIPPLES + [('Cooldown (s)', 'cooldown', 0, 5, .01)]),
    ('music', 'Music ripples', RIPPLES + [
        ('Cooldown (s)', 'cooldown', .1, 5, .01),
        ('Sensitivity', 'sensitivity', .1, 10, .1),
    ]),
]


def plugged_in():
    for path in Path('/sys/class/power_supply').glob('*/online'):
        try:
            if (path.parent / 'type').read_text().strip() == 'Mains' and path.read_text().strip() == '1':
                return True
        except OSError:
            continue
    return False


def edit(key, value, city=None):
    import tomlkit
    doc = tomlkit.parse(SETTINGS.read_text())
    if key in ROLES:
        overrides = doc.setdefault('overrides', tomlkit.table())
        if value is None:
            overrides.pop(key, None)
        else:
            overrides[key] = value
    elif '.' in key:
        section, field = key.split('.')
        doc.setdefault(section, tomlkit.table())[field] = value
    elif key == 'reset':
        doc['overrides'] = tomlkit.table()
    else:
        doc[key] = value
    if city:
        doc['weather']['city'] = city
    with NamedTemporaryFile('w', dir=SETTINGS.parent, delete=False) as temp:
        temp.write(tomlkit.dumps(doc))
    Path(temp.name).replace(SETTINGS)


def status(cfg):
    if not cfg['animate']:
        return 'Paused'
    return 'Enabled on AC' if plugged_in() else 'Still on battery · resumes on AC'


def run_settings():
    from pond import Canvas, read_config
    from wallpaper import Gtk, Gdk, Gio, GLib, watch_files, watch_power

    class Settings(Gtk.Window):
        def __init__(self):
            super().__init__(title='Koi Pond')
            self.connect('destroy', lambda *_: Gtk.main_quit())
            self.connect('key-press-event', self.keys)
            self.set_default_size(935, 900)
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
            tabs = Gtk.Notebook()
            box.add(tabs)
            colours = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, margin=10)
            tabs.append_page(colours, Gtk.Label(label='Colours'))
            tabs.append_page(self.interactions(), Gtk.Label(label='Interactions'))
            tabs.append_page(self.weather_settings(), Gtk.Label(label='Weather'))
            row = Gtk.Box(spacing=12)
            colours.add(row)
            self.note = Gtk.Label(xalign=0)
            row.pack_start(self.note, True, True, 0)
            reset = Gtk.Button(label='Reset colours')
            reset.connect('clicked', lambda *_: self.change('reset', None))
            row.add(reset)
            grid = Gtk.Grid(column_spacing=12, row_spacing=5)
            colours.add(grid)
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
            self.lock_state = Path(os.environ.get('XDG_RUNTIME_DIR', '/run/user/' + str(os.getuid()))) / 'koi-pond' / 'lock.state'
            self.conditions = Gio.File.new_for_path(str(self.lock_state)).monitor_file(Gio.FileMonitorFlags.NONE, None)
            self.conditions.connect('changed', lambda *_: self.show_weather())
            self.watchers = watch_files(self.refresh)
            self.power = watch_power(self.refresh)
            self.refresh()

        def interactions(self):
            self.defaults = tomllib.loads(Path(__file__).with_name('pond.toml').read_text())
            self.controls = {}
            grid = Gtk.Grid(column_spacing=8, row_spacing=4, margin=10)
            for i, (key, label, fields) in enumerate(INTERACTIONS):
                button = Gtk.CheckButton(label=label)
                button.connect('toggled', lambda w, k: self.change(k, w.get_active()), key + '.enabled')
                grid.attach(button, 0, 2*i, 1, 2)
                controls = {}
                for col, (name, field, lo, hi, step) in enumerate(fields, 1):
                    spin = Gtk.SpinButton.new_with_range(lo, hi, step)
                    spin.set_numeric(True)
                    spin.set_width_chars(5)
                    spin.set_tooltip_text(f'{name}  ·  {lo}–{hi}')
                    spin.connect('value-changed', lambda w, k: self.change(k, w.get_value()),
                                 key + '.' + field)
                    grid.attach(Gtk.Label(label=name, xalign=0), col, 2*i, 1, 1)
                    grid.attach(spin, col, 2*i+1, 1, 1)
                    controls[field] = spin
                self.controls[key] = button, controls
            hint = Gtk.Label(label='Applies to the wallpaper and Hyprlock on AC. Music uses all playback audio.',
                             xalign=0, margin_top=6)
            grid.attach(hint, 0, 8, 6, 1)
            return grid

        def weather_settings(self):
            grid = Gtk.Grid(column_spacing=16, row_spacing=4, margin=10)
            self.weather_buttons = {}
            group = None
            for row, (key, description) in enumerate(WEATHER.items()):
                button = Gtk.RadioButton.new_with_label_from_widget(group, key.title())
                group = button
                button.connect('toggled', self.select_weather, key)
                grid.attach(button, 0, row, 1, 1)
                if key == 'auto':
                    location = Gtk.Box(spacing=8)
                    self.city = Gtk.Entry(placeholder_text='Town, country code')
                    self.city.set_tooltip_text('For example, Paris, FR. Press Enter to apply.')
                    self.city.connect('activate', self.set_city)
                    self.city.connect('changed', lambda w: self.weather_buttons['auto'].set_sensitive(bool(w.get_text().strip())))
                    use = Gtk.Button(label='Use city')
                    use.connect('clicked', self.set_city)
                    location.pack_start(self.city, True, True, 0)
                    location.add(use)
                    grid.attach(location, 1, row, 1, 1)
                else:
                    grid.attach(Gtk.Label(label=description, xalign=0), 1, row, 1, 1)
                self.weather_buttons[key] = button
            self.density = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 25, 200, 5)
            self.density.set_hexpand(True)
            self.density.set_value_pos(Gtk.PositionType.RIGHT)
            self.density.add_mark(100, Gtk.PositionType.BOTTOM, None)
            self.density.connect('format-value', lambda _, v: f'{v:.0f}%')
            self.density.connect('value-changed', lambda w: self.change('weather.density', w.get_value()/100))
            grid.attach(Gtk.Label(label='Density', xalign=0), 0, len(WEATHER), 1, 1)
            grid.attach(self.density, 1, len(WEATHER), 1, 1)
            self.report = Gtk.Label(xalign=0)
            grid.attach(self.report, 0, len(WEATHER) + 1, 2, 1)
            return grid

        def set_city(self, *_):
            city = self.city.get_text().strip()
            if city:
                edit('weather.mode', 'auto', city)
                self.refresh()
            else:
                self.city.grab_focus()

        def select_weather(self, button, mode):
            if not self.loading and button.get_active():
                if mode == 'auto':
                    self.set_city()
                else:
                    self.change('weather.mode', mode)

        def show_weather(self):
            if not hasattr(self, 'weather'):
                return
            weather = self.weather
            if weather['mode'] in ('auto', 'nearby'):
                mode, status = 'clear', 'waiting'
                try:
                    for line in self.lock_state.read_text().splitlines():
                        if line.startswith('local '):
                            _, mode, status = line.split()
                except (OSError, ValueError):
                    pass
                info = {'updated': mode.title(), 'waiting': 'Waiting for conditions',
                        'unknown-city': 'City not found', 'unavailable': 'Update unavailable'}.get(status, '')
                self.report.set_text(f'Open-Meteo  ·  {info}  ·  Every 15 minutes while active')
                weather = dict(weather, mode=mode)
            else:
                self.report.set_text('Auto and Nearby use Open-Meteo. Manual weather stays offline.')
            self.sample.render(0, self.colors, weather)
            self.preview.queue_draw()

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
                for key, (button, controls) in self.controls.items():
                    values = {**self.defaults[key], **cfg.get(key, {})}
                    button.set_active(values['enabled'])
                    for field, spin in controls.items():
                        spin.set_value(values[field])
                weather = cfg['weather']
                self.weather, self.colors = weather, colors
                if not self.city.has_focus():
                    self.city.set_text(weather.get('city', ''))
                self.weather_buttons['auto'].set_sensitive(bool(self.city.get_text().strip()))
                self.weather_buttons[weather['mode']].set_active(True)
                self.density.set_sensitive(weather['mode'] != 'clear')
                self.density.set_value(weather['density'] * 100)
                self.show_weather()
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
    parser.add_argument('command', nargs='?', default='settings', choices=['settings', 'toggle', 'pause', 'resume', 'status', 'weather'])
    parser.add_argument('mode', nargs='?', choices=WEATHER)
    parser.add_argument('--city', help='Town and optional country code for weather auto')
    parser.add_argument('--notify', action='store_true')
    args = parser.parse_args()
    if args.city and args.mode != 'auto':
        parser.error('--city requires weather auto')
    if args.command == 'weather':
        if not args.mode:
            parser.error('choose auto, nearby, clear, rain, snow or breeze')
        if args.mode == 'auto' and not (args.city or tomllib.loads(SETTINGS.read_text()).get('weather', {}).get('city', '')).strip():
            parser.error('set a town with --city first')
        edit('weather.mode', args.mode, args.city)
        print(f'Weather · {args.mode}')
        return
    if args.mode:
        parser.error('a mode is only valid with weather')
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
