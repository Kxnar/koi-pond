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

unset WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE SWAYSOCK WAYLAND_SOCKET DISPLAY DBUS_SESSION_BUS_ADDRESS
export HOME="$root/test home" XDG_RUNTIME_DIR="$root/run" KOI_POWER_SUPPLY_DIR="$root/power"
export XDG_CONFIG_HOME="$root/config" XDG_DATA_HOME="$root/data" XDG_CACHE_HOME="$root/cache"
export PATH="$HOME/.local/bin:$PATH" WLR_BACKENDS=headless WLR_RENDERER=pixman
export WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1
mkdir -m 700 "$HOME" "$XDG_RUNTIME_DIR" "$KOI_POWER_SUPPLY_DIR" "$root/bin"
export PATH="$root/bin:$PATH"
# Serve deterministic responses without sending a city or IP to a weather provider.
cat > "$root/bin/curl" <<'STUB'
#!/bin/sh
case "$*" in
    *geocoding-api.open-meteo.com*) echo '{"results":[{"latitude":48,"longitude":2}]}' ;;
    *ipwho.is*) echo '{"latitude":48,"longitude":2}' ;;
    *api.open-meteo.com*) echo '{"current":{"weather_code":71,"wind_speed_10m":5}}' ;;
    *) exit 1 ;;
esac
STUB
chmod +x "$root/bin/curl"
if [[ $# == 1 ]]; then
    tar -xzf "$1" -C "$root"
    installer=("$root/koi-pond/install")
    python3 tests/terminal.py "$root/koi-pond/koi"
    "${installer[@]}" --cli
    # No site packages allowed. Exercise the bundled settings dependency.
    printf '#!/bin/sh\nexec %s -S "$@"\n' "$(command -v python3)" > "$root/bin/python3"
    chmod +x "$root/bin/python3"
else
    installer=(make -s install)
    make -s install-cli
fi
python3 tests/terminal.py "$HOME/.local/bin/koi"
[[ ! -e "$HOME/.local/bin/koi-wallpaper" ]]
"${installer[@]}"
menu="$XDG_DATA_HOME/applications/koi-pond.desktop"
grep -Fq "Exec=\"$HOME/.local/bin/koi-pond\"" "$menu"
if command -v desktop-file-validate >/dev/null; then desktop-file-validate "$menu"; fi
python3 tests/settings.py
koi-pond follow | grep Off
if koi-pond weather auto --city '@nearby' 2>/dev/null; then
    echo 'Accepted a reserved city name'
    exit 1
fi
koi-pond weather snow
koi-pond weather clear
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
state="$XDG_RUNTIME_DIR/koi-pond/weather.state"
for mode in auto nearby; do
    if [[ $mode == auto ]]; then
        koi-pond weather auto --city 'Paris, FR'
    else
        koi-pond weather nearby
    fi
    for _ in {1..100}; do
        if grep -qx 'snow updated' "$state" 2>/dev/null; then break; fi
        sleep .05
    done
    grep -qx 'snow updated' "$state"
    [[ ! -e "$XDG_RUNTIME_DIR/koi-pond/lock.state" && ! -e "$config/hyprlock.conf" ]]
    PYTHONPATH="$HOME/.local/lib/koi-pond" python3 -B -c 'import terminal; assert terminal.settings()[3] == b"snow"'
    koi-pond weather clear
    for _ in {1..100}; do
        [[ ! -e "$state" ]] && break
        sleep .05
    done
    [[ ! -e "$state" ]]
done
koi-pond pause
wait_for_state 'AC still'
sleep .3
grim "$root/c.png"
sleep .4
grim "$root/d.png"
cmp "$root/c.png" "$root/d.png"
app="$HOME/.local/lib/koi-pond"
touch "$app"/{wallpaper,fullscreen,lockscreen}.py
"${installer[@]}"
koi-pond status | grep Paused
[[ ! -e "$app/wallpaper.py" && ! -e "$app/fullscreen.py" && ! -e "$app/lockscreen.py" ]]
koi-pond restart | grep 'Wallpaper restarted'
if kill -0 "$wall" 2>/dev/null; then echo 'Old wallpaper still running'; exit 1; fi
wait "$wall" || true
wall=$(pgrep -nf "$HOME/.local/lib/koi-pond/koi-wallpaper")
koi-pond resume
kill "$wall"
unset wall

# Once Hyprlock's first image is ready, the wallpaper waits on that pose for the
# lock screen. It resumes with the first label, or alone if the locker fails.
sed -i 's/hyprlock = false/hyprlock = true/' "$config/pond.toml"
koi-wallpaper >"$root/log" 2>&1 & wall=$!
wait_for_state 'AC swimming'
sleep .5
for resume in label timeout; do
    "$app/koi-lock" --first-frame
    sleep .4
    grim "$root/e.png"
    sleep .4
    grim "$root/f.png"
    cmp "$root/e.png" "$root/f.png"
    if [[ $resume == label ]]; then "$app/koi-lock" | grep -q '<span'; else sleep 1.5; fi
    sleep .4
    grim "$root/f.png"
    if cmp -s "$root/e.png" "$root/f.png"; then echo "Still waiting after $resume"; exit 1; fi
done
kill "$wall"
wait "$wall"
unset wall

mkdir "$KOI_POWER_SUPPLY_DIR/BAT0"
echo Battery > "$KOI_POWER_SUPPLY_DIR/BAT0/type"
echo Discharging > "$KOI_POWER_SUPPLY_DIR/BAT0/status"
sed -i 's/palette = "reference"/palette = "desktop"/' "$config/pond.toml"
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
"$HOME/.local/lib/koi-pond/install" --uninstall
[[ ! -e "$menu" && ! -e "$HOME/.local/lib/koi-pond" ]]
echo keep > "$HOME/.local/bin/koi"
if "${installer[@]}" 2>/dev/null; then echo 'Overwrote existing command'; exit 1; fi
grep -qx keep "$HOME/.local/bin/koi"
[[ -e "$config/pond.toml" && ! -e "$HOME/.local/bin/koi-wallpaper" ]]
echo 'Koi Pond smoke test passed'
