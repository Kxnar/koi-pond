# Koi Pond

An animated ASCII wallpaper for Linux. Koi swim between lily pads, the colours are editable live, and the pond freezes on battery power.

![Koi swimming among lily pads on a dark background](preview.png)

Works on Wayland compositors with layer-shell support, including Sway and Hyprland. The C++ renderer uses Vulkan with a Cairo fallback.

## Install

On Arch Linux, install the dependencies with

```sh
sudo pacman -S --needed base-devel git wayland wayland-protocols cairo libpng systemd-libs vulkan-icd-loader shaderc ttf-dejavu gtk3 gtk-layer-shell python-gobject python-cairo python-pyudev python-tomlkit
```

Then build and run as your regular user.

```sh
git clone https://github.com/Kxnar/koi-pond.git
cd koi-pond
make install
~/.local/bin/koi-wallpaper
```

Stop any other wallpaper program first. Open **Koi Pond** from your app menu or run `~/.local/bin/koi-pond` to change colours and pause animation.

See [setup](integration/README.md) for other distributions, autostart, Hyprlock and removal.
