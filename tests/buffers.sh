#!/usr/bin/env bash
# Show the same moments through shared memory and through buffers which the
# compositor reads directly, and compare the screens. Needs a GPU, so it does
# not run in CI. Run it with `make test-gpu`, also to try a GPU which is not on
# the list in src/dmabuf.cpp.
set -euo pipefail
skip() { echo "Skipped: $1"; exit 0; }
type sway grim >/dev/null 2>&1 || skip 'needs Sway and grim'
[[ -r /dev/udmabuf && -w /dev/udmabuf ]] || skip 'cannot open /dev/udmabuf'
compgen -G '/dev/dri/renderD*' >/dev/null || skip 'no GPU'
root=$PWD/build/test-buffers # Keeps the screenshots for a look after a failure.
rm -rf "$root"

fail() { echo "$1"; tail -n 5 "$dir"/{sway,log}; exit 1; }

# Each kind of buffer gets a compositor of its own, so that both run at once.
session() {
    dir=$root/$1
    # Not in $dir, since the path of a socket has to be short.
    run=$(mktemp -d /tmp/koi.XXXXXX)
    export XDG_RUNTIME_DIR=$run XDG_CONFIG_HOME=$dir/config KOI_POWER_SUPPLY_DIR=$dir/power
    export KOI_TEST_CLOCK=$dir/clock KOI_BUFFERS=$1 KOI_RENDERER=cpu
    unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY SWAYSOCK HYPRLAND_INSTANCE_SIGNATURE
    mkdir -p "$dir/power" "$XDG_CONFIG_HOME/koi-pond"
    config=$XDG_CONFIG_HOME/koi-pond/pond.toml
    sed 's/^mode = .*/mode = "rain"/' pond.toml > "$config"
    printf 'xwayland disable\noutput * mode --custom 1280x720@60Hz\n' > "$dir/sway.conf"
    WLR_BACKENDS=headless WLR_RENDERER=gles2 WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1 \
        sway -c "$dir/sway.conf" >"$dir/sway" 2>&1 & sw=$!
    trap 'kill ${wall:-} $sw 2>/dev/null || true; wait || true; rm -rf "$run"' EXIT
    for _ in {1..100}; do
        for socket in "$XDG_RUNTIME_DIR"/wayland-*; do
            if [[ -S $socket ]]; then export WAYLAND_DISPLAY=${socket##*/}; break 2; fi
        done
        sleep .05
    done
    [[ -n ${WAYLAND_DISPLAY:-} ]] || { grep -q 'Failed to create renderer' "$dir/sway" && skip 'Sway cannot use the GPU'; fail 'Sway did not start'; }
    export SWAYSOCK
    SWAYSOCK=$(echo "$XDG_RUNTIME_DIR"/sway-ipc.*)

    ms=0
    echo $ms > "$KOI_TEST_CLOCK"
    LD_PRELOAD=$PWD/build/test-clock.so ./koi-wallpaper >"$dir/log" 2>&1 & wall=$!
    for _ in {1..100}; do grep -q swimming "$dir/log" && break; sleep .05; done
    swim; shot start
    swim; shot later
    ! cmp -s "$dir/start.ppm" "$dir/later.ppm" || fail "$1: the fish do not move"
    expect_direct yes
    # Not every width suits the GPU. This one falls back to shared memory.
    swaymsg -q -- output HEADLESS-1 mode --custom 1366x768@60Hz; swim; shot odd-width
    swaymsg -q -- output HEADLESS-1 mode --custom 1280x720@60Hz; swim; shot resized
    expect_direct yes
    swaymsg -q create_output; swim; shot two-screens
    swaymsg -q output HEADLESS-2 unplug; swim; shot unplugged
    sed -i 's/^animate = true/animate = false/' "$config"; sleep .5; shot paused
    expect_direct no # A still pond should not hold on to the larger buffers.
    sed -i 's/^animate = false/animate = true/' "$config"; sleep .3; swim; shot resumed
    expect_direct yes
    kill -0 $wall || fail "$1: the wallpaper stopped"
}
swim() {
    for _ in {1..12}; do
        ms=$((ms + 90))
        echo $ms > "$KOI_TEST_CLOCK"
        sleep .05
    done
    sleep .1
}
shot() { grim -t ppm "$dir/$1.ppm"; }
expect_direct() {
    local found=no
    [[ $(ls -l /proc/$wall/fd) != *dmabuf* ]] || found=yes
    [[ $KOI_BUFFERS == direct ]] || set -- no
    [[ $found == "$1" ]] || fail "$KOI_BUFFERS: direct buffers in use: $found, expected $1"
}

(session shm) & a=$!
(session direct) & b=$!
status=0
wait $a || status=1
wait $b || status=1
for image in "$root"/shm/*.ppm; do
    other=$root/direct/${image##*/}
    [[ $status == 0 ]] || break
    cmp "$image" "$other" || { echo "Different screen: $(basename "$image" .ppm)"; status=1; }
done
[[ $status == 0 ]] || exit 1
images=("$root"/shm/*.ppm)
echo "${#images[@]} screens are the same through shared memory and direct buffers"
