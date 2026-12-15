"""Native pond bindings and the shared configuration and weather readers."""

import ctypes as ct
import os
import tomllib
from pathlib import Path

CONFIG = Path(os.environ.get('XDG_CONFIG_HOME') or Path.home() / '.config')
THEMES = CONFIG / 'desktop-theme'
SETTINGS = CONFIG / 'koi-pond/pond.toml'
RUNTIME = Path(os.environ.get('XDG_RUNTIME_DIR') or f'/run/user/{os.getuid()}')
WEATHER_STATE = RUNTIME / 'koi-pond/weather.state'
# Installed modules and the release archive live next to the library.
ROOT = Path(__file__).resolve().parent
if ROOT.name == 'python' and (ROOT.parent / 'src').is_dir():
    ROOT = ROOT.parent
DEFAULTS = ROOT / 'pond.toml'
lib = ct.CDLL(str(ROOT / 'libpond.so'))
lib.pond_role.argtypes = (ct.c_int,)
lib.pond_role.restype = ct.c_char_p
ROLES = []
while name := lib.pond_role(len(ROLES)):
    ROLES.append(name.decode())
Colors = ct.c_uint32 * len(ROLES)
lib.pond_config.argtypes = (ct.c_char_p, ct.c_char_p, Colors, ct.c_char_p, ct.c_size_t)
lib.pond_config.restype = ct.c_bool
lib.pond_plugged_in.argtypes = ()
lib.pond_plugged_in.restype = ct.c_bool
plugged_in = lib.pond_plugged_in
lib.pond_new.argtypes = (ct.c_int, ct.c_int)
lib.pond_new.restype = ct.c_void_p
lib.pond_weather.argtypes = (ct.c_void_p, ct.c_char_p, ct.c_double)
lib.pond_weather.restype = None
lib.pond_render.argtypes = (ct.c_void_p, ct.c_double, Colors, ct.c_void_p)
lib.pond_free.argtypes = (ct.c_void_p,)
lib.pond_render.restype = lib.pond_free.restype = None


def validate(text):
    colors = Colors()
    message = ct.create_string_buffer(512)
    valid = lib.pond_config(text.encode(), os.fsencode(THEMES), colors, message, len(message))
    result = message.value.decode(errors='replace')
    if not valid:
        raise ValueError(result)
    return result, colors


def read_config(path=SETTINGS):
    text = path.read_text()
    cfg = tomllib.loads(text)
    theme, colors = validate(text)
    weather = cfg.setdefault('weather', {})
    weather.setdefault('mode', 'clear')
    weather.setdefault('density', 1.0)
    return cfg, theme, colors


def local_weather():
    """Read the wallpaper's observation without starting a second network client."""
    try:
        mode, status = WEATHER_STATE.read_text().split()
        if mode in ('clear', 'rain', 'snow', 'breeze'):
            return mode, status
    except (OSError, ValueError):
        pass
    return 'clear', 'waiting'


class Canvas:
    def __init__(self, width, height):
        import cairo

        self.pixels = (ct.c_uint32 * (width * height))()
        self.image = cairo.ImageSurface.create_for_data(self.pixels, cairo.FORMAT_RGB24, width, height)
        self.handle = lib.pond_new(width, height)

    def render(self, t, colors, weather=None):
        weather = weather or {}
        lib.pond_weather(self.handle, weather.get('mode', 'clear').encode(), weather.get('density', 1.0))
        self.image.flush()
        lib.pond_render(self.handle, t, colors, self.pixels)
        self.image.mark_dirty()
        return self.image

    def __del__(self):
        if hasattr(self, 'handle'):
            lib.pond_free(self.handle)
