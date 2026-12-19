#!/usr/bin/env bash
# Run from the project root with Sway and grim installed.
set -euo pipefail
root=$(mktemp -d)
cleanup() {
    if [[ -n ${wall:-} ]]; then kill "$wall" 2>/dev/null || true; fi
    if [[ -n ${sw:-} ]]; then kill "$sw" 2>/dev/null || true; fi
    wait || true
    rm -rf "$root"
}
trap cleanup EXIT

unset HYPRLAND_INSTANCE_SIGNATURE SWAYSOCK WAYLAND_SOCKET DISPLAY DBUS_SESSION_BUS_ADDRESS
export HOME="$root/home" XDG_RUNTIME_DIR="$root/run" KOI_POWER_SUPPLY_DIR="$root/power"
export XDG_CONFIG_HOME="$root/config" XDG_DATA_HOME="$root/data" XDG_CACHE_HOME="$root/cache"
export PATH="$HOME/.local/bin:$PATH" WLR_BACKENDS=headless WLR_RENDERER=pixman
export WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1
mkdir -m 700 "$HOME" "$XDG_RUNTIME_DIR" "$KOI_POWER_SUPPLY_DIR"
make -s install
config="$XDG_CONFIG_HOME/koi-pond"
printf 'xwayland disable\noutput * mode 960x540\n' > "$root/sway.conf"
sway -c "$root/sway.conf" >"$root/sway.log" 2>&1 & sw=$!
for _ in {1..100}; do
    for socket in "$XDG_RUNTIME_DIR"/wayland-*; do
        if [[ -S $socket ]]; then export WAYLAND_DISPLAY="${socket##*/}"; break 2; fi
    done
    sleep .05
done
[[ -S "$XDG_RUNTIME_DIR/${WAYLAND_DISPLAY:-}" ]] || { cat "$root/sway.log"; exit 1; }

wait_for_state() {
    for _ in {1..100}; do
        if grep -q "$1" "$root/log"; then return; fi
        sleep .05
    done
    cat "$root/log"
    exit 1
}

koi-wallpaper >"$root/log" 2>&1 & wall=$!
wait_for_state 'AC swimming'
[[ ! -e "$config/hyprlock.conf" ]]
sleep .5
grim "$root/a.png"
sleep .4
grim "$root/b.png"
if cmp -s "$root/a.png" "$root/b.png"; then echo 'No motion detected'; exit 1; fi
koi-pond pause
wait_for_state 'AC still'
sleep .3
grim "$root/c.png"
sleep .4
grim "$root/d.png"
cmp "$root/c.png" "$root/d.png"
make -s install
koi-pond status | grep Paused
koi-pond restart | grep 'Wallpaper restarted'
if kill -0 "$wall" 2>/dev/null; then echo 'Old wallpaper still running'; exit 1; fi
wait "$wall" || true
wall=$(pgrep -nf "$HOME/.local/lib/koi-pond/koi-wallpaper")
koi-pond resume
kill "$wall"
unset wall

mkdir "$KOI_POWER_SUPPLY_DIR/BAT0"
echo Battery > "$KOI_POWER_SUPPLY_DIR/BAT0/type"
echo Discharging > "$KOI_POWER_SUPPLY_DIR/BAT0/status"
sed -i 's/hyprlock = false/hyprlock = true/;s/palette = "reference"/palette = "desktop"/' "$config/pond.toml"
koi-pond resume | grep battery
koi-wallpaper >"$root/log" 2>&1 & wall=$!
wait_for_state 'Original desktop battery still'
for _ in {1..100}; do
    [[ -s "$config/hyprlock.conf" ]] && break
    sleep .05
done
[[ -s "$config/hyprlock.conf" && -s "$XDG_RUNTIME_DIR/koi-pond/still.png" ]]
kill "$wall"
wait "$wall"
unset wall
make -s uninstall
[[ -e "$config/pond.toml" && ! -e "$HOME/.local/bin/koi-wallpaper" ]]
echo 'Koi Pond smoke test passed'
