import ctypes as ct
import os
import re
import tomllib
from pathlib import Path

CONFIG = Path(os.environ.get('XDG_CONFIG_HOME', Path.home()/'.config'))
THEMES = CONFIG/'desktop-theme'
SETTINGS = CONFIG/'koi-pond'/'pond.toml'
ROLES = 'water wave glint pad_dark pad rim vein violet pearl pollen ivory scarlet copper gold honey fin silk eye'.split()
Colors = ct.c_uint32 * len(ROLES)
lib = ct.CDLL(str(Path(__file__).with_name('libpond.so')))
lib.pond_new.argtypes = (ct.c_int, ct.c_int)
lib.pond_new.restype = ct.c_void_p
lib.pond_weather.argtypes = (ct.c_void_p, ct.c_char_p, ct.c_double)
lib.pond_weather.restype = None
lib.pond_render.argtypes = (ct.c_void_p, ct.c_double, Colors, ct.c_void_p)
lib.pond_free.argtypes = (ct.c_void_p,)
lib.pond_render.restype = lib.pond_free.restype = None


def plugged_in():
    supplies = Path(os.environ.get('KOI_POWER_SUPPLY_DIR', '/sys/class/power_supply'))
    for path in supplies.glob('*/type'):
        try:
            if path.read_text().strip() != 'Battery':
                continue
            scope = path.parent / 'scope'
            if scope.exists() and scope.read_text().strip() == 'Device':
                continue
            if (path.parent / 'status').read_text().strip() == 'Discharging':
                return False
        except OSError:
            continue
    return True


def desktop_palette():
    try:
        theme = (THEMES/'current').read_text().strip()
        colors = tomllib.loads((THEMES/'palettes'/f'{theme}.toml').read_text())['colors']
        return theme, colors
    except (OSError, ValueError, KeyError):
        return 'Original', {}


def read_config(path=SETTINGS):
    cfg = tomllib.loads(path.read_text())
    preset = cfg['palette']
    theme, desktop = desktop_palette() if preset != 'reference' else ('Original', {})
    if not desktop and preset in ('auto', 'desktop'):
        preset = 'reference'
    if preset == 'auto':
        preset = 'reference' if theme == 'caelus' else 'desktop'
    if preset not in ('reference', 'desktop'):
        raise ValueError('Expected auto, reference or desktop')
    if type(cfg['animate']) is not bool or not 1 <= cfg['fps'] <= 60 or not .05 <= cfg['speed'] <= 5:
        raise ValueError('Expected animate true/false, fps 1–60, speed 0.05–5')
    weather = cfg.setdefault('weather', {})
    if weather.setdefault('mode', 'clear') not in ('auto', 'nearby', 'clear', 'rain', 'snow', 'breeze'):
        raise ValueError('Expected auto, nearby, clear, rain, snow or breeze')
    density = weather.setdefault('density', 1.)
    if type(density) not in (int, float) or not .25 <= density <= 2:
        raise ValueError('Expected weather density 0.25–2')
    rgb = {}
    for role in ROLES:
        name, *amount = cfg.get('overrides', {}).get(role, cfg[preset][role]).split()
        value = desktop.get(name, name)
        if not re.fullmatch('#[0-9a-fA-F]{6}', value):
            raise ValueError(f'Invalid colour for {role}: {value}')
        weight = float(amount[0]) if amount else 1.
        if not 0 <= weight <= 1 or len(amount)>1:
            raise ValueError(f'Invalid intensity for {role}')
        base = rgb.get('water', 0)
        target = int(value[1:], 16)
        rgb[role] = 0
        for shift in (0, 8, 16):
            bg = (base >> shift) & 255
            fg = (target >> shift) & 255
            rgb[role] |= round(bg + (fg - bg) * weight) << shift
    return cfg, theme, Colors(*rgb.values())


class Canvas:
    def __init__(self, width, height):
        import cairo
        self.pixels = (ct.c_uint32*(width*height))()
        self.image = cairo.ImageSurface.create_for_data(self.pixels, cairo.FORMAT_RGB24, width, height)
        self.handle = lib.pond_new(width, height)

    def render(self, t, colors, weather=None):
        weather = weather or {}
        lib.pond_weather(self.handle, weather.get('mode', 'clear').encode(), weather.get('density', 1.))
        self.image.flush()
        lib.pond_render(self.handle, t, colors, self.pixels)
        self.image.mark_dirty()
        return self.image

    def __del__(self):
        if hasattr(self, 'handle'):
            lib.pond_free(self.handle)
