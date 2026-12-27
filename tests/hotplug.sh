#!/usr/bin/env bash
# Run against a private headless Sway with support for "output ... unplug".
set -euo pipefail
root=$(mktemp -d)
cleanup() {
    if [[ -n ${wall:-} ]]; then kill -CONT "$wall" 2>/dev/null || true; kill "$wall" 2>/dev/null || true; fi
    if [[ -n ${sw:-} ]]; then kill "$sw" 2>/dev/null || true; fi
    wait || true
    rm -rf "$root"
}
trap cleanup EXIT
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY SWAYSOCK HYPRLAND_INSTANCE_SIGNATURE
export HOME="$root" XDG_RUNTIME_DIR="$root" XDG_CONFIG_HOME="$root/config"
export KOI_POWER_SUPPLY_DIR="$root/power" KOI_BUFFERS=shm KOI_RENDERER=cpu
mkdir -p "$XDG_CONFIG_HOME/koi-pond" "$KOI_POWER_SUPPLY_DIR"
sed 's/^animate = true/animate = false/' pond.toml > "$XDG_CONFIG_HOME/koi-pond/pond.toml"
echo 'xwayland disable' > "$root/sway.conf"
WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=2 WLR_LIBINPUT_NO_DEVICES=1 \
    sway -c "$root/sway.conf" >"$root/sway.log" 2>&1 & sw=$!
export SWAYSOCK="$root/sway-ipc.$UID.$sw.sock"
for _ in {1..100}; do
    for socket in "$root"/wayland-*; do
        if [[ -S "$socket" && -S "$SWAYSOCK" ]]; then export WAYLAND_DISPLAY="${socket##*/}"; break 2; fi
    done
    sleep .05
done
[[ -n ${WAYLAND_DISPLAY:-} ]] || { cat "$root/sway.log"; exit 1; }
WAYLAND_DEBUG=client ./koi-wallpaper >"$root/log" 2>"$root/trace" & wall=$!
for _ in {1..100}; do
    if grep -q 'AC still' "$root/log"; then break; fi
    sleep .05
done
grep -q 'AC still' "$root/log"
# Queue more resizes than there are buffers before the paused client can
# dispatch a release. Only the last size matters once it catches up.
kill -STOP "$wall"
for width in 801 802 803; do
    swaymsg -q -- output HEADLESS-1 mode --custom "${width}x600@60Hz"
done
kill -CONT "$wall"
for _ in {1..100}; do
    if grep -q 'create_buffer(.* 803, 600,' "$root/trace"; then break; fi
    sleep .03
done
grep -q 'create_buffer(.* 803, 600,' "$root/trace" || {
    echo 'Paused wallpaper missed the final size'
    grep -E 'configure\(|create_buffer\(|wl_buffer.*release' "$root/trace" | tail -16
    exit 1
}
swaymsg -q output HEADLESS-2 unplug
for _ in {1..100}; do
    if grep -Eq 'wl_output[@#][0-9]+\.release\(' "$root/trace"; then
        kill -0 "$wall"
        echo 'Unplugged output released'
        exit 0
    fi
    sleep .03
done
echo 'Missing wl_output.release after unplug'
grep -E 'wl_output|global_remove' "$root/trace" | tail -12
exit 1
