# Interactions

Open **Koi Pond** and use the **Pond** and **Tuning** tabs or edit `~/.config/koi-pond/pond.toml`. Each section has its own `enabled = false`. Set it to `true` to turn on that effect. Changes apply to the desktop as soon as you save. Start a new lock session to pick up changes to Hyprlock widgets.

| Section | What to tune |
| --- | --- |
| `[follow]` | Move the cursor over exposed wallpaper. Increase `speed` to catch up faster, `spread` to give the fish more space, or `linger` to hold their attention after the cursor stops. |
| `[chase]` | The first chase starts immediately. For a six-second chase once a minute, use `duration = 6` and `interval = 60`. Pairs rotate. `speed` controls pursuit and `gap` leaves space behind the leader’s tail. A duration at least as long as the interval gives continuous chases. |
| `[click]` | Press a mouse button over the pond. Adjust `radius`, `duration`, `intensity` and the minimum time between presses with `cooldown`. |
| `[music]` | Raise `sensitivity` for subtler hits or lower it to isolate strong beats. `cooldown` sets the minimum spacing in seconds. Try 0.18 for quick rhythms or 0.35 for a calmer pond. `radius` sets the largest bass ring, `duration` sets the fade time and `intensity` controls brightness. |

Times are seconds. Distances and speeds scale from pixels and pixels per second at 1920×1080. [The example settings](pond.toml) give the ranges. With both behaviours on, one koi pursues the leader while the others follow the pointer. The latest four splashes share the existing ring slots with ambient water.

Music mode pauses random water rings so each new ripple comes from a sound or a click. Bass pulses below the centre, mids on the left and treble on the upper right. Repeated hits make concentric rings. Stronger hits spread farther and brighten the water rings briefly. The pond listens for attacks in each frequency range, so a sustained note can fade to still water.

Music responds to **all playback** on the default PipeWire-Pulse or PulseAudio output, including notifications. The optional `build/koi-music` process reads only that output’s monitor, sends only frequency band levels and changes to the pond and saves no audio. It exits when disabled or paused.

Run `koi-pond toggle` to freeze or resume the pond. Battery power freezes the wallpaper automatically. On Hyprland, true fullscreen pauses the covered wallpaper. Maximised windows leave it running. A visible animated lock can still request effects over a fullscreen app.

The lock uses the existing 1920×1080 artwork and refresh rate (up to about 15 fps). Stock Hyprlock handles clicks on the pond label with its [onclick action](https://wiki.hypr.land/hypr-ecosystem/user/hyprlock/). Keep the lock cursor visible for clicks. Follow reads Hyprland’s [cursor position](https://wiki.hypr.land/configuring/core/advanced-configuration/using-hyprctl/) on label updates. Clicks use the position when the action runs. Without cursor IPC, lock pointer effects are unavailable. Without the wallpaper daemon, the label falls back to ordinary routes. The pond never requests keyboard input.
