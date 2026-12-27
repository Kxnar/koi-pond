# Koi Pond

An animated ASCII pond for your terminal or Wayland desktop. The koi can follow your cursor, chase one another and make ripples in time with your music.

![Three ASCII koi swimming between lily pads](assets/preview.gif)

## The extra `o`

The box was already empty in buffer A, so when A came round again the pond never told the compositor to erase the orange `o` left by buffer B. Comparing against the last frame shown cut [frames with stale pixels](bench/results/frames-581a892-vs-622d19f.json) from **115 of 625 to zero** in the two-buffer simulation.

![Magnified pond frames. The boxed spot is empty in A, then orange in B. When A returns, the old compositor view keeps the orange character and the fixed one clears it.](assets/stale-pixels.png)

## Run it

[Download v1.2.0 for Linux x86-64](https://github.com/Kxnar/koi-pond/releases/download/v1.2.0/koi-pond-linux-x86_64.tar.gz).

With Python 3.11+ and a truecolour terminal, run

```sh
tar -xzf koi-pond-linux-x86_64.tar.gz
cd koi-pond
./koi
```

**Space** pauses and resumes. **q** quits. The terminal player needs no installation.

For wallpaper on Sway, Hyprland or another Wayland desktop with layer-shell, stop your current wallpaper program and run

```sh
./install
~/.local/bin/koi-wallpaper
```

Open **Koi Pond** from the app menu to change colours, add weather or turn on [interactions](INTERACTIONS.md). The wallpaper freezes on battery and resumes on mains power.

[Build from source](integration/README.md#build-from-source) · [Start at login](integration/README.md#start-at-login) · [Hyprlock](integration/README.md#hyprland-and-hyprlock) · [Uninstall](integration/README.md#uninstall)

## What it costs

The benchmarks compare [`581a892`](https://github.com/Kxnar/koi-pond/commit/581a8922f0f3a0279e9d59029f8491f1f49c2b4f) (before) with [`622d19f`](https://github.com/Kxnar/koi-pond/commit/622d19f785d118513119ed187e187736f79816a1) (after). Median CPU time to draw a frame fell **42.7–52.7%** across five scenes with one or two buffers. That measures the renderer in isolation.

The wallpaper ran at a median 30 fps in all five configurations on a Ryzen 7 5700U with integrated Radeon graphics. These are medians of eight five-second runs at 1920×1080 in headless Sway.

| Median | CPU before (shared) | CPU shared | CPU direct | Vulkan before | Vulkan after |
|---|---:|---:|---:|---:|---:|
| Pond CPU, % of a core | 2.89 | 1.77 | 1.85 | 0.88 | 0.93 |
| Sway CPU, % of a core | 3.29 | 2.99 | 1.50 | 1.45 | 1.47 |
| Pond instructions, M/frame | 3.681 | 1.243 | 1.347 | 0.076 | 0.074 |
| Sway instructions, M/frame | 1.155 | 0.860 | 0.352 | 0.092 | 0.092 |
| Pond GPU, µs/frame | 0 | 0 | 0 | 1525 | 1760 |
| Sway GPU, µs/frame | 1752 | 1512 | 1351 | 400 | 366 |
| Pond memory, MiB PSS | 5.2 | 5.4 | 17.4 | 17.8 | 18.0 |
| Sway memory, MiB PSS | 75.3 | 75.5 | 71.5 | 64.0 | 64.1 |

With shared memory, the pond used 1.77% of one core, down from 2.89%. Direct buffers cut Sway’s CPU use at the cost of about 12 MiB more memory in the pond. Vulkan used the least client CPU overall, but its median GPU time went up and the ranges overlap. The laptop was plugged in. [Measurements, ranges and commands](bench/README.md)

## How it works

Each fish follows a curved path. A travelling bend moves down its spine, and the nearest spine segment determines each character’s position on the fish. That keeps the markings attached as the fish turns.

The CPU renderer shades four wave cells at a time on AVX2 and reuses colour blends until the palette changes. It keeps a character grid for each buffer so it only repaints changed cells. A separate copy of the last frame shown tells Wayland which parts of the screen to update, even when the next buffer is two frames old.

On supported AMD systems the compositor can read the CPU’s buffers directly. Other systems use shared memory. The optional Vulkan renderer computes the grid on the GPU and draws a quad for each visible character.

## Checking the picture

The CPU renderer produced identical images on both commits for all 1,250 [benchmark frames](bench/README.md#drawing-a-frame). To check what a compositor sees, the test copies only the regions marked as changed. With two alternating buffers, stale pixels appeared in 115 of 625 frames before the fix and none after it.

`make test` checks the CPU output against a frozen scalar renderer and four reference images. [Screenshot tests](bench/README.md#checking-screenshots) compare eight moments on each renderer against its own earlier build. CPU and Vulkan use different rounding, so `make test-vulkan` checks their grids within tolerances.
