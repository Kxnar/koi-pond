# Koi Pond

Animated ASCII koi for my Hyprland desktop and Hyprlock. The pond follows the desktop palette and freezes on battery.

![Koi Pond](preview.png)

This setup uses my desktop-theme palettes, GTK 3, gtk-layer-shell, PyGObject, Pycairo, pyudev and tomlkit.

Build in `~/.local/src/koi-pond` with `make`. The settings live in `~/.config/koi-pond/pond.toml`. The launcher, user service, shortcut and desktop-theme patch are in [integration](integration/).

**Super + Shift + P** toggles motion. Open **Koi Pond** to change colours.
