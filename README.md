# Koi Pond

An animated ASCII pond for your terminal or Wayland desktop. On the desktop, the koi can chase each other, follow your cursor and send ripples across the water in time with your music.

![Three ASCII koi swimming between lily pads](assets/preview.gif)

## Try it in a terminal

[Download Koi Pond for Linux x86-64](https://github.com/Kxnar/koi-pond/releases/latest/download/koi-pond-linux-x86_64.tar.gz). You’ll need Python 3.11+ and a truecolour terminal. From your downloads folder, run

```sh
tar -xzf koi-pond-linux-x86_64.tar.gz
cd koi-pond
./koi
```

**Space** pauses and resumes. **q** quits. Nothing gets installed.

## Use it as wallpaper

On Sway, Hyprland or another Wayland desktop with layer-shell, stop your current wallpaper program. From the same folder, run

```sh
./install
~/.local/bin/koi-wallpaper
```

Open **Koi Pond** from your app menu or run `~/.local/bin/koi-pond` in another terminal. Change colours, add rain or turn on [interactions](INTERACTIONS.md). The wallpaper freezes on battery and resumes when you plug in. If it gets stuck, choose **Restart wallpaper** in the settings or run `koi-pond restart`.

[Build from source](integration/README.md#build-from-source) · [Start at login](integration/README.md#start-at-login) · [Hyprlock](integration/README.md#hyprland-and-hyprlock) · [Uninstall](integration/README.md#uninstall)
