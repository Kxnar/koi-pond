# Koi Pond

Animated ASCII koi for my Hyprland desktop and Hyprlock. The pond follows the desktop palette and freezes on battery.

![Koi Pond](preview.png)

This setup uses my desktop-theme palettes, GTK 3, gtk-layer-shell, PyGObject, Pycairo, pyudev and tomlkit.

Build in `~/.local/src/koi-pond` with `make`. The settings live in `~/.config/koi-pond/pond.toml`. The launcher, user service, shortcut and desktop-theme patch are in [integration](integration/).

**Super + Shift + P** toggles motion. Open **Koi Pond** to change colours.

Choose rain, snow or a breeze in **Koi Pond → Weather**. Adjust the density from 25% to 200% or select **Clear** to turn weather off (the default). You can also run `koi-pond weather snow`.

**Auto** follows a city (e.g. `koi-pond weather auto --city "Paris, FR"`). **Nearby** estimates your location hourly via [ipwho.is](https://ipwhois.io/). Both use curl to check [Open-Meteo](https://open-meteo.com/) every 15 minutes while the wallpaper is active. Manual modes stay offline.

Open **Koi Pond → Interactions** to enable [cursor following, chases and ripples](INTERACTIONS.md) on the wallpaper and Hyprlock. All four start off. Building the music helper requires libpulse and FFTW.
