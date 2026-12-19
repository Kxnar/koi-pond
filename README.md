# Koi Pond

An animated ASCII wallpaper for Linux. Koi swim between lily pads, the colours are editable live, and the pond freezes on battery power.

![Koi swimming among lily pads on a dark background](preview.png)

Works on Wayland compositors with layer-shell support, including Sway and Hyprland. The C++ renderer defaults to a lightweight damage-tracked Wayland SHM backend (set `KOI_RENDERER=vulkan` to opt into the Vulkan compute backend).

## Terminal

Run `koi` in a truecolour terminal. Press **Space** to pause or resume and **q** to quit. Playback is independent of the wallpaper, even on battery.

For just the terminal version, run `make install-cli` from this directory with Make, a C++17 compiler and Python 3.11+ installed. Launch it with `~/.local/bin/koi`. The full install also includes `koi-pond cli`.

## Install

On Arch Linux, install the dependencies with

```sh
sudo pacman -S --needed base-devel git wayland wayland-protocols libpulse shaderc gtk3 gtk-layer-shell python-gobject python-cairo python-pyudev python-tomlkit
```

Then build and run as your regular user.

```sh
git clone https://github.com/Kxnar/koi-pond.git
cd koi-pond
make install
~/.local/bin/koi-wallpaper
```

Stop any other wallpaper program first. Open **Koi Pond** from your app menu or run `~/.local/bin/koi-pond` to change colours and pause animation. If the wallpaper gets stuck, choose **Restart wallpaper** there or run `koi-pond restart`.

Choose rain, snow or a breeze in **Koi Pond → Weather**. Adjust the density from 25% to 200% or select **Clear** to turn weather off (the default). You can also run `koi-pond weather snow`.

**Auto** follows a city (e.g. `koi-pond weather auto --city "Paris, FR"`). **Nearby** estimates your location hourly via [ipwho.is](https://ipwhois.io/). Both use curl to check [Open-Meteo](https://open-meteo.com/) every 15 minutes while the wallpaper is active. Manual modes stay offline.

Open **Koi Pond → Interactions** to enable [cursor following, chases and ripples](INTERACTIONS.md) on the wallpaper and Hyprlock. All four start off. Building the music helper requires libpulse.

See [setup](integration/README.md) for other distributions, autostart, Hyprlock and removal.
