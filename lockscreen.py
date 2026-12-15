"""Publish scene metadata only on settings or power changes, never on a frame timer."""
import os
import time
from pathlib import Path
from tempfile import NamedTemporaryFile
import cairo
from pond import Canvas, SETTINGS


def replace(path, data):
    with NamedTemporaryFile('wb', dir=path.parent, delete=False) as tmp:
        tmp.write(data)
    Path(tmp.name).replace(path)


def publish(scene):
    runtime = Path(os.environ['XDG_RUNTIME_DIR'])/'koi-pond'
    runtime.mkdir(mode=0o700, exist_ok=True)
    moving = scene.ac and scene.cfg['animate']
    speed = scene.cfg['speed'] if moving else 0
    state = f'{scene.elapsed} {time.monotonic()} {speed}\n'
    state += ' '.join(f'{value:06x}' for value in scene.colors)
    weather = scene.cfg['weather']
    if weather['mode'] != 'clear':
        state += f"\nweather {weather['mode']} {weather['density']}"
    replace(runtime/'lock.state', state.encode())

    # A lock that starts on battery or paused needs no periodic commands.
    # The image also supplies the frozen frame if power changes during a lock.
    if moving:
        image = cairo.ImageSurface(cairo.FORMAT_RGB24, 16, 9)
        cr = cairo.Context(image)
        cr.set_source_rgb(*(((scene.colors[0] >> i) & 255)/255 for i in (16, 8, 0)))
        cr.paint()
    else:
        image = Canvas(1920, 1080).render(scene.elapsed, scene.colors, weather)
    with NamedTemporaryFile('wb', dir=runtime, delete=False) as tmp:
        image.write_to_png(tmp)
    Path(tmp.name).replace(runtime/'still.png')

    layout = f"""# Managed by Koi Pond
image {{
    path = {runtime}/still.png
    size = 1080
    rounding = 0
    border_size = 0
    reload_time = {1 if moving else -1}
    zindex = 0
}}
"""
    if moving:
        helper = Path(__file__).with_name('koi-lock')
        interval = max(66, round(1000 / scene.cfg['fps']))
        layout += f"""label {{
    text = cmd[update:{interval}] exec {helper}
    text_align = left
    font_family = DejaVu Sans Mono Bold
    font_size = 9
    zindex = 1
}}
"""
    config = SETTINGS.parent/'hyprlock.conf'
    if not config.exists() or config.read_text() != layout:
        replace(config, layout.encode())
