# Setup

The terminal player works independently of the desktop. It needs Python 3.11+ and a truecolour terminal. The wallpaper also needs a Wayland session with `wlr-layer-shell`, such as Sway or Hyprland.

## Linux download

Extract the [Linux x86-64 archive](https://github.com/Kxnar/koi-pond/releases/latest) and open a terminal in the extracted folder. The binaries target glibc-based systems such as Ubuntu 24.04, Debian 13 and current Arch Linux. If a library version is too old, build from source below.

- `./koi` plays the pond without installing anything.
- `./install --cli` installs just the player as `~/.local/bin/koi`.
- `./install` installs the player, wallpaper, settings and app menu entry for your account. Run it again to upgrade. Your settings stay in place.

Start the wallpaper with `~/.local/bin/koi-wallpaper`. Press **Ctrl+C** in that terminal to stop it. If the background is hidden, check for another wallpaper program. Add `~/.local/bin` to your PATH to use the short commands below.

## Build from source

For **terminal only**, install Git, Make, a C++17 compiler and Python 3.11+. Clone the repository and run `make install-cli` in it.

For the **full desktop app**, install the following packages first.

**Arch Linux**

```sh
sudo pacman -S --needed base-devel git wayland wayland-protocols libpulse shaderc python python-tomlkit
```

**Ubuntu 24.04 or Debian 13**

```sh
sudo apt install build-essential git pkg-config libwayland-dev wayland-protocols libpulse-dev glslc python3 python3-tomlkit
```

Then build and install as your regular user.

```sh
git clone https://github.com/Kxnar/koi-pond.git
cd koi-pond
make install
~/.local/bin/koi-wallpaper
```

The CPU renderer uses direct buffers when the compositor and AMD driver support them, `/dev/udmabuf` is accessible and the width is a multiple of 64 pixels. Otherwise it uses Wayland shared memory. To force shared memory, run `KOI_BUFFERS=shm ~/.local/bin/koi-wallpaper`. To try Vulkan, run `KOI_RENDERER=vulkan ~/.local/bin/koi-wallpaper`.

The music helper needs a PulseAudio or PipeWire-Pulse output. The optional `koi-pond gui` colour editor uses GTK 3, PyGObject, Pycairo and pyudev.

## Start at login

Add `~/.local/bin/koi-wallpaper` to your compositor’s startup commands. For example, in Sway use

```text
exec ~/.local/bin/koi-wallpaper
```

Alternatively, if your session starts `graphical-session.target` and exports `WAYLAND_DISPLAY` to systemd, run these commands from the extracted folder or checkout. Choose one startup method.

```sh
install -Dm644 integration/koi-pond.service ~/.config/systemd/user/koi-pond.service
systemctl --user daemon-reload
systemctl --user enable --now koi-pond.service
```

## Controls

Run `koi-pond` for settings. Use **Tab** to switch panels, **↑/↓** to move, **←/→** to adjust, **Enter** to select and **q** to quit. Bind `koi-pond toggle` to a shortcut, or use `pause`, `resume` and `status`. If the wallpaper gets stuck, `koi-pond restart` restarts it, through the systemd user service if you use it. Add `--notify` for a notification if notify-send is installed. Terminal playback has its own pause control, even on battery.

Edit `~/.config/koi-pond/pond.toml` to change frame rate, speed or individual colours. Changes apply while the wallpaper is running. If set, `XDG_CONFIG_HOME` replaces `~/.config`.

The default palette is self-contained. For an external palette, set `palette = "desktop"`. Koi Pond reads the name from `desktop-theme/current` under the config directory and looks up the roles used in [pond.toml](../pond.toml) in the `[colors]` table of `desktop-theme/palettes/<name>.toml`. Missing theme files fall back to the original colours. The legacy `auto` option follows the same rule for every theme. To keep the original colours, select `reference`.

## Weather

Choose **Weather** in settings or run `koi-pond weather snow`. Clear, rain, snow and breeze work offline. Clear is the default. Adjust density from 25% to 200%.

Two optional modes use curl to check [Open-Meteo](https://open-meteo.com/) every 15 minutes while the wallpaper is active. `koi-pond weather auto --city "Paris, FR"` looks up a town. `koi-pond weather nearby` also estimates your location hourly via [ipwho.is](https://ipwhois.io/). The terminal player and settings preview reuse the wallpaper’s observation without Hyprlock or additional network requests.

## Hyprland and Hyprlock

On Hyprland the wallpaper automatically watches for fullscreen windows and sleeping displays. To use the pond as Hyprlock artwork, set `hyprlock = true` in pond.toml. Once the wallpaper has generated the file, include it in your existing Hyprlock configuration with

```text
source = ~/.config/koi-pond/hyprlock.conf
```

Keep your input field above the artwork with `zindex = 2`. The snippet uses a 1080p layout and DejaVu Sans Mono. The wallpaper must be running to supply the artwork. Remove the source line before disabling the integration or uninstalling.

## Uninstall

Stop the wallpaper and remove any startup command you added. If you set up the systemd service, run `systemctl --user disable --now koi-pond.service` and remove `~/.config/systemd/user/koi-pond.service`.

```sh
~/.local/lib/koi-pond/install --uninstall
```

This keeps your settings. You can also run `make uninstall` in the checkout.

## Test

Run `make test` for the renderer, audio analysis and terminal player. With Sway and grim installed, run `tests/smoke.sh` to test a fresh install on a headless display. To test the downloadable archive, run `integration/package.sh` with curl installed, then `tests/smoke.sh build/koi-pond-linux-x86_64.tar.gz`.

Compare two builds with `python3 tests/benchmark.py /path/to/previous/libpond.so ./libpond.so`. This measures CPU rendering at 1920×1080 in four weather modes, alternates the run order and checks the last frame of each run for pixel differences. It excludes compositor and GPU time.
