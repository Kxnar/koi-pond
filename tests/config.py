"""The UI and wallpaper validate the same settings before accepting edits."""

import os
from tempfile import TemporaryDirectory

with TemporaryDirectory() as directory:
    os.environ['XDG_CONFIG_HOME'] = directory
    from pond import DEFAULTS, ROLES, THEMES, read_config, validate

    original = DEFAULTS.read_text()
    cfg, theme, colors = read_config(DEFAULTS)
    assert theme == 'Original'
    assert ROLES == list(cfg['reference'])
    assert list(colors) == [int(color[1:], 16) for color in cfg['reference'].values()]

    automatic = original.replace('palette = "reference"', 'palette = "auto"')
    assert list(validate(automatic)[1]) == list(colors)
    palettes = THEMES / 'palettes'
    palettes.mkdir(parents=True)
    roles = {value.split()[0] for value in cfg['desktop'].values()}
    for name in ('caelus', 'another-theme'):
        (THEMES / 'current').write_text(name)
        (palettes / f'{name}.toml').write_text('[colors]\n' + ''.join(f'{r} = "#010203"\n' for r in roles))
        theme, colors = validate(automatic)
        assert theme == name and set(colors) == {0x010203}

    for field, bad_value in (
        ('fps = 30', 'fps = 0'),
        ('speed = 1.0', 'speed = 10'),
        ('hyprlock = false', 'hyprlock = 1'),
        ('speed = 380', 'speed = 1'),
        ('mode = "clear"', 'mode = "auto"'),
    ):
        assert field in original
        try:
            validate(original.replace(field, bad_value, 1))
        except ValueError:
            continue
        raise AssertionError(f'Accepted {bad_value}')
