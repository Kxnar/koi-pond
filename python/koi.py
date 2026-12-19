"""Koi Pond settings and command-line controls."""

import argparse
import os
import shutil
import signal
import subprocess
import sys
import time
import tomllib
from pathlib import Path
from tempfile import NamedTemporaryFile

from pond import (
    DEFAULTS,
    ROLES,
    SETTINGS,
    THEMES,
    WEATHER_STATE,
    local_weather,
    plugged_in,
    read_config,
    validate,
)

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
    ('Duration (s)', 'duration', 0.2, 8, 0.1),
    ('Brightness', 'intensity', 0.1, 4, 0.05),
]
INTERACTIONS = [
    (
        'follow',
        'Follow cursor',
        [
            ('Speed (px/s)', 'speed', 60, 1000, 10),
            ('Spread (px)', 'spread', 30, 400, 5),
            ('Linger (s)', 'linger', 0.2, 60, 0.1),
        ],
    ),
    (
        'chase',
        'Chase fish',
        [
            ('Every (s)', 'interval', 2, 600, 1),
            ('Duration (s)', 'duration', 1, 60, 0.5),
            ('Speed (px/s)', 'speed', 60, 1000, 10),
            ('Tail gap (px)', 'gap', 0, 400, 5),
        ],
    ),
    ('click', 'Click ripples', RIPPLES + [('Cooldown (s)', 'cooldown', 0, 5, 0.01)]),
    (
        'music',
        'Music ripples',
        RIPPLES
        + [
            ('Cooldown (s)', 'cooldown', 0.1, 5, 0.01),
            ('Sensitivity', 'sensitivity', 0.1, 10, 0.1),
        ],
    ),
]


def edit(key, value, city=None):
    # The Linux archive includes the unmodified pure-Python wheel.
    wheel = str(Path(__file__).with_name('tomlkit.whl'))
    if wheel not in sys.path and Path(wheel).is_file():
        sys.path.insert(0, wheel)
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
    text = tomlkit.dumps(doc)
    validate(text)
    with NamedTemporaryFile('w', dir=SETTINGS.parent, delete=False) as temp:
        temp.write(text)
    Path(temp.name).replace(SETTINGS)


def status(cfg):
    if not cfg['animate']:
        return 'Paused'
    return 'Playing' if plugged_in() else 'Still on battery · resumes on AC'


def toggle_follow(cfg):
    enabled = not cfg.get('follow', {}).get('enabled', False)
    edit('follow.enabled', enabled)
    return 'Follow cursor · ' + ('On' if enabled else 'Off')


def wallpapers():
    # Match this desktop session only, not another login or a nested compositor.
    keys = 'WAYLAND_DISPLAY', 'XDG_RUNTIME_DIR'
    found = []
    for proc in Path('/proc').glob('[0-9]*'):
        try:
            if (proc / 'comm').read_text().strip() != 'koi-wallpaper':
                continue
            env = dict(item.split('=', 1) for item in
                       (proc / 'environ').read_bytes().decode(errors='replace').split('\0') if '=' in item)
        except OSError:
            continue
        if all(env.get(key) == os.environ.get(key) for key in keys):
            found.append(int(proc.name))
    return found


def stop_wallpapers():
    # A stuck wallpaper may ignore SIGTERM.
    for sig in (signal.SIGTERM, signal.SIGKILL):
        for pid in wallpapers():
            try:
                os.kill(pid, sig)
            except ProcessLookupError:
                pass
        end = time.monotonic() + 2
        while wallpapers():
            if time.monotonic() > end:
                break
            time.sleep(.05)
        else:
            return


def restart():
    def service(*args):
        return subprocess.run(['systemctl', '--user', *args, 'koi-pond.service'],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0

    if not os.environ.get('WAYLAND_DISPLAY'):
        return 'Restart failed · no Wayland session'
    if shutil.which('systemctl') and (service('is-active') or service('is-enabled')):
        service('stop')
        stop_wallpapers()
        started = service('start')
    else:
        stop_wallpapers()
        try:
            child = subprocess.Popen([DEFAULTS.with_name('koi-wallpaper')],
                                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.DEVNULL, start_new_session=True)
            child.wait(timeout=.5)
            started = False
        except subprocess.TimeoutExpired:
            started = True
        except OSError:
            started = False
    return 'Wallpaper restarted' if started else 'Restart failed · run koi-wallpaper to see why'


def run_settings():
    import curses
    import re

    defaults = tomllib.loads(DEFAULTS.read_text())
    tabs = ['Pond', 'Tuning', 'Weather', 'Colours']

    def rows_for(tab, cfg, colors):
        # Each row carries its setting, label, current value and adjustment options.
        if tab == 0:
            for group, label, _ in INTERACTIONS:
                yield group + '.enabled', label, cfg.get(group, {}).get('enabled', False), None
            yield 'animate', 'Animation', cfg['animate'], None
            yield 'speed', 'Swimming speed', cfg['speed'], (0.05, 5, 0.05)
            yield 'fps', 'Frames per second', cfg['fps'], (1, 60, 1)
            yield 'palette', 'Palette', cfg['palette'], ('auto', 'desktop', 'reference')
            yield 'restart', 'Restart wallpaper', '', None
        elif tab == 1:
            for group, label, fields in INTERACTIONS:
                values = {**defaults[group], **cfg.get(group, {})}
                for name, field, lo, hi, step in fields:
                    yield group + '.' + field, label + ' / ' + name, values[field], (lo, hi, step)
        elif tab == 2:
            weather = cfg['weather']
            for mode in WEATHER:
                label = mode.title()
                if mode == 'auto':
                    label += ' / ' + (weather.get('city') or 'Set city')
                yield 'weather.mode', label, 'Active' if weather['mode'] == mode else '', mode
            yield 'weather.density', 'Density (%)', weather['density'] * 100, (25, 200, 5)
        else:
            for role, rgb in zip(ROLES, colors):
                label = role.replace('_', ' ').title()
                if role in cfg.get('overrides', {}):
                    label += ' *'
                yield role, label, f'#{rgb:06x}', None

    def panel(screen):
        curses.set_escdelay(30)
        curses.curs_set(0)
        accent = curses.A_BOLD
        if curses.has_colors():
            curses.use_default_colors()
            curses.init_pair(1, curses.COLOR_YELLOW, -1)
            accent |= curses.color_pair(1)

        def put(y, line, style=0):
            if 0 <= y < height and width > 4:
                screen.addnstr(y, 2, line, width - 4, style)

        def prompt(label):
            value = ''
            while True:
                screen.move(height - 2, 0)
                screen.clrtoeol()
                put(height - 2, label + value + '_', accent)
                ch = screen.get_wch()
                if ch in ('\n', '\r', curses.KEY_ENTER):
                    return value.strip()
                if ch in ('\x1b', curses.KEY_RESIZE):
                    return ''
                if ch in ('\x7f', '\b', curses.KEY_BACKSPACE):
                    value = value[:-1]
                elif isinstance(ch, str) and ch.isprintable() and len(value + label) < width - 5:
                    value += ch

        tab = index = 0
        note = ''
        while True:
            cfg, theme, colors = read_config()
            rows = list(rows_for(tab, cfg, colors))
            height, width = screen.getmaxyx()
            screen.erase()
            screen.timeout(750)
            if height < 10 or width < 42:
                put(0, 'Resize to 42 × 10 or larger')
                if screen.getch() in (27, ord('q')):
                    return
                continue
            put(1, f'KOI POND    {theme}  ·  {status(cfg)}', curses.A_BOLD)
            put(
                3,
                '  '.join(f'[{i + 1} {t}]' if i == tab else f'{i + 1} {t}' for i, t in enumerate(tabs)),
                accent,
            )
            count = height - 9
            start = max(0, index - count + 1)
            for i, (_, label, val, _) in enumerate(rows[start : start + count], start):
                if isinstance(val, bool):
                    val = 'On' if val else 'Off'
                elif isinstance(val, float):
                    val = f'{val:g}'
                marker = '› ' if i == index else '  '
                size = width - 8 - len(str(val))
                put(5 + i - start, f'{marker}{label[:size]:<{size}}  {val}', accent if i == index else 0)
            key, label, value, options = rows[index]
            hint = 'Space / Enter  toggle'
            if key == 'weather.mode':
                hint = 'Enter  ' + WEATHER[options]
            elif key == 'restart':
                hint = 'Enter  restart if the pond is stuck'
            elif key in ROLES:
                hint = 'Enter  set hex colour    r  revert    *  custom'
            elif key == 'palette':
                hint = 'h/l  cycle palette'
            elif options:
                hint = f'h/l  adjust    Enter  type value    {options[0]}–{options[1]}'
            put(height - 3, note or hint, accent)
            put(height - 2, 'f follow  q quit  j/k move  Tab switch  ←/→ adjust  Space select')
            ch = screen.getch()
            note = ''
            if ch == -1:
                continue
            screen.timeout(-1)
            if ch in (27, ord('q')):
                return
            if ch in (9, curses.KEY_BTAB) or ord('1') <= ch <= ord('4'):
                if ch in (9, curses.KEY_BTAB):
                    tab = (tab + (1 if ch == 9 else -1)) % len(tabs)
                else:
                    tab = ch - ord('1')
                index = 0
            elif ch in (ord('j'), curses.KEY_DOWN, ord('k'), curses.KEY_UP):
                index = (index + (1 if ch in (ord('j'), curses.KEY_DOWN) else -1)) % len(rows)
            elif ch in (ord('g'), curses.KEY_HOME, ord('G'), curses.KEY_END):
                index = 0 if ch in (ord('g'), curses.KEY_HOME) else len(rows) - 1
            elif ch == ord('f'):
                note = toggle_follow(read_config()[0])
            elif ch == ord('r') and key in ROLES:
                edit(key, None)
            elif ch in (10, 13, 32, curses.KEY_ENTER, ord('h'), ord('l'), curses.KEY_LEFT, curses.KEY_RIGHT):
                left = ch in (ord('h'), curses.KEY_LEFT)
                right = ch in (ord('l'), curses.KEY_RIGHT)
                direction = int(right) - int(left)
                if key == 'restart':
                    if not direction:
                        note = restart()
                elif isinstance(value, bool):
                    edit(key, direction > 0 if direction else not value)
                elif key == 'palette':
                    edit(key, options[(options.index(value) + (direction or 1)) % len(options)])
                elif key == 'weather.mode':
                    if direction:
                        continue
                    if options == 'auto':
                        city = prompt('Town, country code: ')
                        if city:
                            edit(key, options, city)
                    else:
                        edit(key, options)
                elif key in ROLES:
                    if not direction:
                        rgb = prompt('Hex colour: ').removeprefix('#')
                        if re.fullmatch('[0-9a-fA-F]{6}', rgb):
                            edit(key, '#' + rgb)
                        elif rgb:
                            note = 'Use six hex digits'
                else:
                    lo, hi, step = options
                    if direction:
                        number = min(hi, max(lo, round(value + direction * step, 4)))
                    else:
                        raw = prompt(label + ': ')
                        if not raw:
                            continue
                        try:
                            number = int(raw) if key == 'fps' else float(raw)
                            if not lo <= number <= hi:
                                raise ValueError
                        except ValueError:
                            note = f'Enter a number from {lo} to {hi}'
                            continue
                    edit(key, number / 100 if key == 'weather.density' else number)

    curses.wrapper(panel)


def run_gui():
    from monitors import Gdk, Gio, GLib, Gtk, watch_files, watch_power
    from pond import Canvas

    class Settings(Gtk.Window):
        def __init__(self):
            super().__init__(title='Koi Pond')
            self.connect('destroy', lambda *_: Gtk.main_quit())
            self.connect('key-press-event', self.keys)
            self.set_default_size(935, 900)
            scroll = Gtk.ScrolledWindow()
            self.add(scroll)
            box = Gtk.Box(
                orientation=Gtk.Orientation.VERTICAL,
                spacing=12,
                margin=20,
                halign=Gtk.Align.CENTER,
                valign=Gtk.Align.CENTER,
            )
            scroll.add(box)
            top = Gtk.Box(spacing=12)
            box.add(top)
            self.title_label = Gtk.Label(xalign=0)
            top.pack_start(self.title_label, True, True, 0)
            self.mode = Gtk.ComboBoxText()
            self.mode.set_no_show_all(True)
            for key, name in [
                ('auto', 'Auto · follow theme'),
                ('desktop', 'Desktop colours'),
                ('reference', 'Original pond'),
            ]:
                self.mode.append(key, name)
            self.mode.connect('changed', lambda w: self.change('palette', w.get_active_id()))
            top.add(self.mode)
            self.motion = Gtk.ToggleButton(label='Animate')
            self.motion.connect('toggled', lambda w: self.change('animate', w.get_active()))
            top.add(self.motion)
            again = Gtk.Button(label='Restart')
            again.set_tooltip_text('Restart the wallpaper if it is stuck')
            again.connect('clicked', lambda *_: self.note.set_text(restart()))
            top.add(again)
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
            labels = [
                'Water',
                'Ripples',
                'Rings',
                'Leaf shadow',
                'Leaf',
                'Leaf rim',
                'Leaf veins',
                'Petals',
                'Petal tips',
                'Pollen',
                'Ivory scales',
                'Red scales',
                'Copper scales',
                'Gold scales',
                'Honey scales',
                'Fins',
                'Scale edge',
                'Eyes',
            ]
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
            self.conditions = Gio.File.new_for_path(str(WEATHER_STATE)).monitor_file(
                Gio.FileMonitorFlags.NONE, None
            )
            self.conditions.connect('changed', lambda *_: self.show_weather())
            self.watchers = watch_files(self.refresh)
            self.power = watch_power(self.refresh)
            self.refresh()

        def interactions(self):
            self.defaults = tomllib.loads(DEFAULTS.read_text())
            self.controls = {}
            grid = Gtk.Grid(column_spacing=8, row_spacing=4, margin=10)
            for i, (key, label, fields) in enumerate(INTERACTIONS):
                button = Gtk.CheckButton(label=label)
                button.connect('toggled', lambda w, k: self.change(k, w.get_active()), key + '.enabled')
                grid.attach(button, 0, 2 * i, 1, 2)
                controls = {}
                for col, (name, field, lo, hi, step) in enumerate(fields, 1):
                    spin = Gtk.SpinButton.new_with_range(lo, hi, step)
                    spin.set_numeric(True)
                    spin.set_width_chars(5)
                    spin.set_tooltip_text(f'{name}  ·  {lo}–{hi}')
                    spin.connect(
                        'value-changed', lambda w, k: self.change(k, w.get_value()), key + '.' + field
                    )
                    grid.attach(Gtk.Label(label=name, xalign=0), col, 2 * i, 1, 1)
                    grid.attach(spin, col, 2 * i + 1, 1, 1)
                    controls[field] = spin
                self.controls[key] = button, controls
            hint = Gtk.Label(
                label='Applies to the wallpaper and Hyprlock on AC. Music uses all playback audio.',
                xalign=0,
                margin_top=6,
            )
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
                    self.city.connect(
                        'changed',
                        lambda w: self.weather_buttons['auto'].set_sensitive(bool(w.get_text().strip())),
                    )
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
            self.density.connect(
                'value-changed', lambda w: self.change('weather.density', w.get_value() / 100)
            )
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
                mode, status = local_weather()
                info = {
                    'updated': mode.title(),
                    'waiting': 'Waiting for conditions',
                    'unknown-city': 'City not found',
                    'unavailable': 'Update unavailable',
                }.get(status, '')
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
            cr.scale(0.5, 0.5)
            cr.set_source_surface(self.sample.image, 0, 0)
            cr.paint()
            return True

        def refresh(self):
            self.loading = True
            try:
                cfg, theme, colors = read_config()
                self.title_label.set_markup('<b>Koi Pond</b>   ·   ' + GLib.markup_escape_text(theme))
                self.mode.set_visible((THEMES / 'current').is_file())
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
    parser.add_argument(
        'command',
        nargs='?',
        default='settings',
        choices=[
            'settings',
            'gui',
            'follow',
            'cli',
            'toggle',
            'pause',
            'resume',
            'restart',
            'status',
            'weather',
        ],
    )
    parser.add_argument('mode', nargs='?', choices=WEATHER)
    parser.add_argument('--city', help='Town and optional country code for weather auto')
    parser.add_argument('--notify', action='store_true')
    args = parser.parse_args()
    if args.city and args.mode != 'auto':
        parser.error('--city requires weather auto')
    if args.command == 'weather':
        if not args.mode:
            parser.error('choose auto, nearby, clear, rain, snow or breeze')
        if (
            args.mode == 'auto'
            and not (
                args.city or tomllib.loads(SETTINGS.read_text()).get('weather', {}).get('city', '')
            ).strip()
        ):
            parser.error('set a town with --city first')
        edit('weather.mode', args.mode, args.city)
        print(f'Weather · {args.mode}')
        return
    if args.mode:
        parser.error('a mode is only valid with weather')
    if args.command == 'cli':
        from terminal import run

        run()
        return
    if args.command == 'settings':
        run_settings()
        return
    if args.command == 'gui':
        try:
            run_gui()
        except (ImportError, ValueError) as error:
            parser.error(f'Cannot open GTK settings ({error}). Run koi-pond for terminal settings.')
        return
    cfg, theme, _ = read_config()
    if args.command == 'follow':
        message = toggle_follow(cfg)
    elif args.command == 'restart':
        message = restart()
    else:
        message = animation_command(args.command, cfg, theme)
    print(message)
    if args.notify and shutil.which('notify-send'):
        subprocess.run(['notify-send', '-t', '1700', 'Koi Pond', message], check=False)


def animation_command(command, cfg, theme):
    if command != 'status':
        cfg['animate'] = not cfg['animate'] if command == 'toggle' else command == 'resume'
        edit('animate', cfg['animate'])
    return f'{status(cfg)} · {theme} · {cfg["palette"]}'


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError) as error:
        sys.exit(f'Koi Pond: {SETTINGS}: {error}')
