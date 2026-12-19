# Setup

Koi Pond targets x86-64 Linux with Wayland and the wlr-layer-shell protocol. It uses the background layer and passes input through to the desktop.

## Dependencies

Build with Make, a C compiler, a C++17 compiler, pkg-config, wayland-scanner, wayland-protocols, glslc and Python 3.11 or newer. Install development files for Wayland client, Cairo, libpng, libudev and the Vulkan loader.

On Debian 13, the corresponding packages are

```sh
sudo apt install build-essential git pkg-config libwayland-dev wayland-protocols libcairo2-dev libpng-dev libudev-dev libvulkan-dev glslc fonts-dejavu-core python3 python3-gi python3-gi-cairo python3-cairo python3-pyudev python3-tomlkit gir1.2-gtk-3.0 gir1.2-gtklayershell-0.1
```

The settings window uses GTK 3, GTK Layer Shell, PyGObject, Pycairo, pyudev and tomlkit. Use the system Python with those modules installed. DejaVu Sans Mono provides the glyphs. To force CPU rendering, run `KOI_RENDERER=cpu ~/.local/bin/koi-wallpaper`.

## Run at login

Add `~/.local/bin/koi-wallpaper` to your compositor's startup commands. For example, in Sway use

```text
exec ~/.local/bin/koi-wallpaper
```

Alternatively, [koi-pond.service](koi-pond.service) is a user unit for sessions that start `graphical-session.target` and export `WAYLAND_DISPLAY` to systemd. Use only one startup method. Include `~/.local/bin` in your desktop session's PATH for the app menu and shortcuts.

## Controls

Run `koi-pond` for the colour editor. Bind `koi-pond toggle` to any shortcut, or use `pause`, `resume` and `status`. If the wallpaper gets stuck, `koi-pond restart` restarts it, through the systemd user service if you use it. Add `--notify` for a notification if notify-send is installed.

Edit `~/.config/koi-pond/pond.toml` to change frame rate, speed or individual colours. Changes apply while the wallpaper is running. If set, `XDG_CONFIG_HOME` replaces `~/.config`.

The default palette is self-contained. For an external palette, set `palette = "desktop"`. Koi Pond reads the name from `desktop-theme/current` under the config directory and looks up the roles used in [pond.toml](../pond.toml) in the `[colors]` table of `desktop-theme/palettes/<name>.toml`. Missing theme files fall back to the original colours.

## Hyprland and Hyprlock

On Hyprland the wallpaper automatically watches for fullscreen windows and sleeping displays. To use the pond as Hyprlock artwork, set `hyprlock = true` in pond.toml. Once the wallpaper has generated the file, include it in your existing Hyprlock configuration with

```text
source = ~/.config/koi-pond/hyprlock.conf
```

Keep your input field above the artwork with `zindex = 2`. The snippet uses a 1080p layout. The wallpaper must be running to supply the artwork. Remove the source line before disabling the integration or uninstalling.

## Remove

Stop the wallpaper, remove any startup command you added and run `make uninstall` in the checkout. This keeps your settings. Running `make install` again also preserves them.

## Test

With Sway and grim installed, run `tests/smoke.sh` from the repository root. It uses a temporary home and a headless display to check installation, motion, pausing, battery behaviour, lock artwork and removal.
