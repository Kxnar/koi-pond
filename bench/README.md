# Benchmarks

```sh
make bench                    # working tree against 581a892
make bench BASE=<ref>         # against another commit
bench/frames.py <old> <new>   # CPU cost of drawing a frame
bench/live.py                 # the running wallpaper and the compositor
bench/power.sh                # battery draw, on battery only
```

You need Python 3.11+, the build dependencies and Sway. Nothing runs in your own session. Refs are exported and built under `~/.cache/koi-pond-bench`, so the checkout stays as it is. Every run saves its JSON there too. Pass `--out bench/results/NAME.json` to keep one here, then run `bench/report.py` to refresh the tables below.

Both native benchmarks default to 1920×1080. Pass `--size 1600 900` to change the output and the glyph size the wallpaper selects. Outside the bundled 7×12 atlas, install Cairo and DejaVu Sans Mono Bold for the same font rasterisation. Both refs use the same host libraries.

For the WebAssembly demo, see the [browser benchmark](#browser-renderer).

## Narrow glyphs on the CPU

At 1600×900 the wallpaper uses six-pixel-wide characters. The old AVX2 renderer fell back to scalar blending at this width. [The new loop](https://github.com/Kxnar/koi-pond/commit/0c1d79ffbd0c0c9f5f866620851bbad1403e9ddb) blends a row in parallel and writes pixels 0–3 and 2–5 with identical values in the overlap. It handles a clipped right edge separately and repaints the union of the old and new ink rows in one pass. The seven-pixel atlas at 1080p already used AVX2, so it gained less.

Against [345d533](https://github.com/Kxnar/koi-pond/commit/345d533904129b16c941fa9acd633c1ff1aefc9b), all **4,500 frame hashes matched**. Damage statistics were unchanged and neither build left any stale pixels. The new renderer was faster in 883 of 900 pairs. Eight fixed-clock screenshots per size also matched on headless Sway.

| Output and raw data | Clear, 1 buffer (µs) | Rain, 2 buffers (µs) | Median CPU time saved | User instructions saved | Faster pairs |
|---|---:|---:|---:|---:|---:|
| [1366×768](results/frames-345d533-vs-0c1d79f-1366x768.json) | 184.5 → 158.9 | 330.7 → 263.7 | 13.9–19.0% | 27.5–35.5% | 299/300 |
| [1600×900](results/frames-345d533-vs-0c1d79f-1600x900.json) | 195.7 → 160.3 | 366.8 → 284.1 | 18.2–22.4% | 35.9–43.7% | 299/300 |
| [1920×1080](results/frames-345d533-vs-0c1d79f-1920x1080.json) | 186.5 → 177.9 | 408.7 → 383.4 | 4.1–6.9% | 2.1–4.3% | 285/300 |

The ranges cover all ten combinations of scene and buffer count. Each percentage is the median paired change across 30 rounds. Each round compares the builds on the same core over 150 frames, using median thread CPU time and mean user instructions per frame. The [frame benchmark](#how-the-frame-benchmark-works) alternated build order. Its sign-test intervals excluded zero for all ten cases at each size.

This was a warm-cache test on a shared Ryzen 7 5700U with GCC 16.2.1 and Cairo 1.18.6. A masked-store prototype reduced instructions but often took longer at 1080p, so the new loop uses overlapping stores. The stripped wallpaper executable grew by 4 KiB to 430,120 bytes.

In a [separate headless Sway run](results/live-345d533-vs-0c1d79f-1600x900.json) at 1600×900 in clear weather, both builds alternated two direct buffers and submitted 150 frames in every five-second window. Client CPU time per frame fell in all ten pairs. The median paired reduction was **16.4%** (range 2.8–23.6%). The medians for each build were 647.7 and 553.4 µs. Client PSS was effectively unchanged at 15.93 and 15.94 MiB, and compositor CPU time rose in two pairs. This measures the wallpaper process on a virtual output. It says nothing about display latency or power draw.

```sh
nice -n 5 python3 bench/frames.py 345d533 0c1d79f --size 1366 768 --rounds 30 --frames 30
nice -n 5 python3 bench/frames.py 345d533 0c1d79f --size 1600 900 --rounds 30 --frames 30
nice -n 5 python3 bench/frames.py 345d533 0c1d79f --size 1920 1080 --rounds 30 --frames 30
python3 bench/live.py --size 1600 900 --rounds 10 --seconds 5 --paused 3 \
    before=345d533,KOI_RENDERER=cpu after=0c1d79f,KOI_RENDERER=cpu
```

## Drawing a frame

The original CPU renderer ([`581a892`](https://github.com/Kxnar/koi-pond/commit/581a8922f0f3a0279e9d59029f8491f1f49c2b4f)) and the integrated renderer ([`622d19f`](https://github.com/Kxnar/koi-pond/commit/622d19f785d118513119ed187e187736f79816a1)). The frame hashes matched in all 1,250 comparisons. When the simulated compositor alternated buffers, 115 of 625 frames had stale pixels on the original build, compared with zero on the integrated build. [Raw frame data](results/frames-581a892-vs-622d19f.json).

<!-- frames-581a892-vs-622d19f.json -->
`python3 bench/frames.py 581a892 622d19f --out bench/results/frames-581a892-vs-622d19f.json`, 2026-12-27 02:25 UTC. AMD Ryzen 7 5700U with Radeon Graphics, Linux 7.3.7-arch1-1, g++ (GCC) 16.2.1 20260810, governor performance, mains, load average 17.9 to 12.4.

| Scene | Buffers | p50 µs | p95 µs | p99 µs | User instructions, M | p50, 622d19f against 581a892 | Instructions |
| --- | --- | --- | --- | --- | --- | --- | --- |
| clear | 1 | 177.5 (172.7 to 322.4) | 193.6 (176.4 to 337.3) | 218.4 (181.0 to 353.7) | 1.14 | -52.7% (-57.0% to -51.0%) | -68.4% (-68.4% to -68.4%) |
| rain | 1 | 254.8 (241.2 to 455.9) | 366.3 (265.5 to 521.4) | 420.9 (285.7 to 574.4) | 1.53 | -49.8% (-52.5% to -35.8%) | -67.6% (-67.6% to -67.6%) |
| snow | 1 | 222.8 (209.9 to 484.1) | 254.6 (216.5 to 760.0) | 287.0 (225.1 to 826.7) | 1.39 | -52.3% (-53.6% to -39.6%) | -67.2% (-67.2% to -67.2%) |
| breeze | 1 | 210.7 (202.9 to 358.7) | 257.1 (210.5 to 616.6) | 282.7 (216.8 to 719.7) | 1.33 | -50.9% (-54.8% to -45.0%) | -66.9% (-66.9% to -66.9%) |
| effects | 1 | 238.2 (229.1 to 455.6) | 292.2 (242.8 to 507.5) | 344.3 (263.4 to 776.2) | 1.55 | -51.0% (-54.5% to -44.3%) | -67.5% (-67.5% to -67.5%) |
| clear | 2 | 202.3 (193.6 to 395.5) | 249.3 (203.1 to 456.4) | 306.9 (222.7 to 492.9) | 1.24 | -51.4% (-55.7% to -49.4%) | -68.8% (-68.8% to -68.8%) |
| rain | 2 | 380.9 (349.1 to 574.3) | 471.2 (394.1 to 761.4) | 532.1 (457.7 to 904.1) | 1.66 | -42.7% (-59.8% to -20.6%) | -67.7% (-67.7% to -67.7%) |
| snow | 2 | 273.7 (263.5 to 562.4) | 350.4 (284.8 to 624.0) | 429.0 (295.5 to 694.4) | 1.51 | -49.1% (-59.6% to -43.3%) | -67.3% (-67.3% to -67.3%) |
| breeze | 2 | 280.4 (237.8 to 465.7) | 371.1 (269.4 to 570.3) | 485.6 (290.5 to 608.2) | 1.46 | -46.8% (-49.3% to -33.3%) | -67.5% (-67.5% to -67.5%) |
| effects | 2 | 347.5 (302.6 to 578.8) | 506.0 (357.4 to 828.4) | 612.9 (380.3 to 1137.1) | 1.66 | -43.1% (-50.2% to -19.4%) | -67.4% (-67.4% to -67.4%) |

| Scene | Buffers | Damaged area | Sum of rectangles | Rectangles | Changed cells | Frames with stale pixels |
| --- | --- | --- | --- | --- | --- | --- |
| clear | 1 | 24.9% | 24.9% | 51.2 | 1717 | 0 of 125 |
| rain | 1 | 48.6% | 48.6% | 77.2 | 3232 | 0 of 125 |
| snow | 1 | 40.0% | 40.0% | 119.8 | 2212 | 0 of 125 |
| breeze | 1 | 29.9% | 29.9% | 62.6 | 2060 | 0 of 125 |
| effects | 1 | 36.7% | 36.7% | 55.0 | 2793 | 0 of 125 |
| clear | 2 | 24.9% | 24.9% | 51.2 | 2376 | 0 of 125 |
| rain | 2 | 48.6% | 48.6% | 77.2 | 4018 | 0 of 125 |
| snow | 2 | 40.0% | 40.0% | 119.8 | 3020 | 0 of 125 |
| breeze | 2 | 29.9% | 29.9% | 62.6 | 2865 | 0 of 125 |
| effects | 2 | 36.7% | 36.7% | 55.0 | 3555 | 0 of 125 |
<!-- end -->

## The running wallpaper

The same two commits, with the new CPU renderer tested both through shared memory and with automatic buffer selection. On this laptop the latter used direct buffers. Vulkan is opt-in on both builds. Each variant ran for eight five-second windows. The load averages below are the one-minute values at the start and end.

The shared-memory comparison changes the whole renderer, so it cannot isolate an effect from tighter damage rectangles. Direct buffers let Sway skip the texture upload, but the client keeps two full-sized buffers. GPU times varied widely, including a higher median for the new Vulkan client. PSS measures proportional process memory, excluding separate GPU allocations. [Raw live data](results/live-581a892-vs-622d19f.json).

<!-- live-581a892-vs-622d19f.json -->
`python3 bench/live.py --rounds 8 --seconds 5 --paused 3 --out bench/results/live-581a892-vs-622d19f.json shm-base=581a892,KOI_RENDERER=cpu shm-new=622d19f,KOI_RENDERER=cpu,KOI_BUFFERS=shm cpu-auto=622d19f,KOI_RENDERER=cpu vk-base=581a892,KOI_RENDERER=vulkan vk-new=622d19f,KOI_RENDERER=vulkan`, 2026-12-27 02:26 UTC. AMD Ryzen 7 5700U with Radeon Graphics, Linux 7.3.7-arch1-1, g++ (GCC) 16.2.1 20260810, governor performance, mains, load average 10.7 to 1.2.

| Moving | shm-base | shm-new | cpu-auto | vk-base | vk-new |
| --- | --- | --- | --- | --- | --- |
| Build and buffers | 581a892, shm | 622d19f, shm | 622d19f, dmabuf | 581a892, vulkan | 622d19f, vulkan |
| Client CPU, % of a core | 2.89 (2.74 to 3.29) | 1.77 (1.70 to 2.05) | 1.85 (1.81 to 2.11) | 0.88 (0.68 to 0.97) | 0.93 (0.85 to 1.04) |
| Compositor CPU, % of a core | 3.29 (2.82 to 4.34) | 2.99 (2.61 to 3.57) | 1.50 (1.43 to 1.59) | 1.45 (1.16 to 1.56) | 1.47 (1.33 to 1.54) |
| Client CPU, µs per frame | 964 (915 to 1098) | 589 (566 to 684) | 619 (603 to 703) | 295 (226 to 325) | 309 (282 to 346) |
| Compositor CPU, µs per frame | 1096 (940 to 1448) | 997 (869 to 1190) | 500 (478 to 531) | 487 (386 to 520) | 489 (443 to 515) |
| Client user instructions, M/frame | 3.681 (3.679 to 3.682) | 1.243 (1.243 to 1.244) | 1.347 | 0.076 | 0.074 |
| Compositor user instructions, M/frame | 1.155 (1.146 to 1.160) | 0.860 (0.859 to 0.911) | 0.352 (0.352 to 0.353) | 0.092 (0.091 to 0.092) | 0.092 |
| Client user instructions, M/s | 110.4 (110.3 to 110.4) | 37.3 | 40.4 | 2.3 (2.2 to 2.3) | 2.2 |
| Compositor user instructions, M/s | 34.6 (34.4 to 34.8) | 25.8 (25.7 to 27.3) | 10.6 (10.5 to 10.6) | 2.7 (2.7 to 2.8) | 2.8 (2.7 to 2.8) |
| Client GPU, µs per frame | 0 | 0 | 0 | 1525 (825 to 2176) | 1760 (976 to 1952) |
| Compositor GPU, µs per frame | 1752 (1132 to 2114) | 1512 (777 to 2073) | 1351 (947 to 1889) | 400 (299 to 634) | 366 (292 to 590) |
| Client GPU, % of the engine | 0.00 | 0.00 | 0.00 | 4.57 (2.47 to 6.52) | 5.27 (2.93 to 5.85) |
| Compositor GPU, % of the engine | 5.25 (3.40 to 6.34) | 4.53 (2.33 to 6.21) | 4.05 (2.84 to 5.66) | 1.20 (0.90 to 1.90) | 1.10 (0.88 to 1.77) |
| Client Pss, MiB | 5.2 (5.2 to 5.3) | 5.4 (5.3 to 5.4) | 17.4 (17.3 to 17.4) | 17.8 (17.7 to 17.9) | 18.0 (14.3 to 18.1) |
| Client Rss, MiB | 13.4 (13.2 to 13.4) | 13.5 (13.4 to 13.5) | 21.5 (21.3 to 21.5) | 31.3 (31.1 to 31.3) | 31.5 (31.4 to 31.5) |
| Client swapped out, MiB | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Compositor Pss, MiB | 75.3 (55.6 to 75.7) | 75.5 (53.4 to 75.7) | 71.5 (53.8 to 71.8) | 64.0 (63.8 to 64.2) | 64.1 (52.4 to 64.2) |
| Client voluntary switches/s | 60.0 | 60.0 | 60.0 (59.9 to 60.0) | 59.9 (58.8 to 59.9) | 60.0 (59.9 to 60.1) |
| Client involuntary switches/s | 0.1 (0.0 to 4.8) | 0.2 (0.0 to 2.4) | 0.0 (0.0 to 0.8) | 0.0 (0.0 to 4.8) | 0.0 (0.0 to 0.2) |
| Compositor voluntary switches/s | 133.2 (133.1 to 133.9) | 129.1 (129.1 to 133.9) | 119.9 (119.9 to 120.1) | 119.9 (117.9 to 120.1) | 119.9 (119.7 to 120.1) |
| Compositor involuntary switches/s | 0.2 (0.0 to 13.0) | 0.2 (0.0 to 0.8) | 0.3 (0.0 to 1.2) | 0.3 (0.0 to 8.0) | 0.2 (0.0 to 0.6) |
| Frames/s | 30.00 | 30.00 | 30.00 | 30.00 (29.60 to 30.00) | 30.00 |
| Frame interval p50, ms | 33.33 (33.29 to 33.35) | 33.33 (33.31 to 33.34) | 33.33 (33.32 to 33.35) | 33.33 (33.33 to 33.35) | 33.33 (33.33 to 33.34) |
| Frame interval p95, ms | 33.98 (33.82 to 34.20) | 33.68 (33.58 to 33.76) | 33.64 (33.55 to 33.77) | 33.51 (33.44 to 33.68) | 33.52 (33.43 to 33.72) |
| Frame interval p99, ms | 34.16 (33.85 to 34.42) | 33.79 (33.69 to 34.00) | 33.81 (33.66 to 33.93) | 33.94 (33.45 to 61.44) | 33.70 (33.44 to 33.88) |
| Frames outside the main buffer, % | 0.0 | 0.0 | 50.0 | 74.7 (74.7 to 75.0) | 66.7 |
| Buffer held p50, ms | 1.18 (1.04 to 1.51) | 1.07 (0.95 to 1.18) | 33.92 (33.84 to 33.94) | - | - |
| Buffer held longest, ms | 1.88 (1.53 to 3.63) | 1.95 (1.50 to 3.29) | 34.63 (34.51 to 34.86) | - | - |

| Paused | shm-base | shm-new | cpu-auto | vk-base | vk-new |
| --- | --- | --- | --- | --- | --- |
| Build and buffers | 581a892, shm | 622d19f, shm | 622d19f, dmabuf | 581a892, vulkan | 622d19f, vulkan |
| Client CPU, % of a core | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Compositor CPU, % of a core | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Client user instructions, M/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Compositor user instructions, M/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Client GPU, % of the engine | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Compositor GPU, % of the engine | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Client Pss, MiB | 1.3 | 1.4 | 1.5 | 12.0 | 12.1 |
| Client Rss, MiB | 5.4 | 5.4 | 5.7 | 24.9 | 25.0 |
| Client swapped out, MiB | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Compositor Pss, MiB | 71.1 | 71.6 | 57.6 | 64.1 | 64.1 |
| Client voluntary switches/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Client involuntary switches/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Compositor voluntary switches/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Compositor involuntary switches/s | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |

Sway alone, without a wallpaper: 0.000% CPU and 0.000% GPU.
<!-- end -->

## Browser renderer

The original [WebAssembly build](https://github.com/Kxnar/koi-pond/commit/eb89cbe4a085c640755c1bb13c3c5437669b24fd) repainted changed cells but sent the whole image to Canvas every frame. [This version](https://github.com/Kxnar/koi-pond/commit/ed21f215d70ecdc8163541b1734ad4c3deecf523) sends just the changed spans. Both use the same simulation, glyph atlas, colours and 30 Hz animation clock.

All 4,320 canvas frames matched. Rendering took less time in all 144 paired measurements. In clear weather at 1920×1080, the new renderer sent 5.4% of the image to Canvas per frame and took 0.780 ms, down from 2.698 ms.

| Canvas | Weather | Before, ms | After, ms | Paired change | Faster pairs | Canvas calls | Area sent |
|---|---|---:|---:|---:|---:|---:|---:|
| 1920×1080 | clear | 2.698 | 0.780 | -71.1% | 18/18 | 274 | 5.4% |
| 1920×1080 | rain | 3.230 | 1.657 | -48.3% | 18/18 | 567 | 11.6% |
| 1920×1080 | snow | 2.402 | 0.910 | -63.3% | 18/18 | 510 | 7.2% |
| 1920×1080 | breeze | 2.898 | 1.135 | -59.8% | 18/18 | 329 | 6.6% |
| 780×1688 | clear | 1.992 | 0.638 | -67.2% | 18/18 | 223 | 5.3% |
| 780×1688 | rain | 1.602 | 0.757 | -52.7% | 18/18 | 399 | 11.4% |
| 780×1688 | snow | 1.870 | 0.712 | -62.2% | 18/18 | 382 | 7.3% |
| 780×1688 | breeze | 1.648 | 0.558 | -66.5% | 18/18 | 253 | 6.3% |

The table shows the median time per frame across 18 pairs of 30-frame batches. Each pair covers the same second of animation in both builds. The percentage is the median of the paired changes, so it can differ from the ratio of the two medians. The last columns show the mean number of Canvas calls and the fraction of the visible image sent per frame. The original used one call covering 100%. [Raw timings, file hashes and frame checks](results/web-eb89cbe-vs-ed21f21.json).

### Reproduce

Use Linux with Node.js, git, tar, flock, the [web build dependencies](../web/README.md) and headless Chromium. Run from the repository root. Only benchmark trusted refs, as the script runs their build scripts.

```sh
npm install --prefix build --no-save --ignore-scripts playwright@1.58.2
build/node_modules/.bin/playwright install --only-shell chromium
NODE_PATH="$PWD/build/node_modules" node bench/web.cjs eb89cbe ed21f21 > web-results.json
```

- Each ref is exported with `git archive` and built using its own `web/build`. Playwright serves those four files locally by intercepting requests. Set `CHROME` to use an existing Chromium executable. This run used Chromium 148.0.7778.96, Playwright 1.58.2 and Node 26.15.1 on a shared Ryzen 7 5700U laptop. Both viewport sizes ran on that laptop. The 390×844 CSS viewport produces a 780×1688 canvas.
- A fixed clock drives the page's own animation callback. After 90 warmup frames, a separate correctness pass reads every canvas frame back and compares SHA-256 hashes of all visible RGBA pixels. The benchmark rejects a frozen scene or a single mismatched frame. It counts the area of each `putImageData` call after clipping to the viewport.
- Timing uses fresh pages with no readbacks or Canvas instrumentation. The builds alternate order each round (AB, BA). The browser's `performance.now()` measures synchronous wall time for simulation, rasterisation and Canvas submission in a tight loop. It excludes display refresh, asynchronous compositing, startup and resize. The test measures neither displayed frame rate nor energy use. Many small writes may cost more on other browsers and graphics backends.

## Checking screenshots

The measured commit is outside the history of `main`. To replay the comparison, fetch it first. You’ll need a GPU, Sway and grim.

```sh
git fetch origin 622d19f785d118513119ed187e187736f79816a1
python3 bench/screens.py 581a892 622d19f
```

The test starts a private compositor, freezes the clock at eight points and compares each renderer to its earlier version. A fallback from Vulkan, a frozen picture or a changed screenshot fails the check. Run `make test-gpu` to compare shared memory and direct buffers through resize, hotplug and pause.

## How the frame benchmark works

`frames.cpp` is compiled against each ref's own headers with the flags from that ref's Makefile. It calls `drawDamageWithState`, the function the wallpaper calls, at the selected size and 30 steps a second. Each round draws five stretches of consecutive frames spread over one 68 second lap of the pond. The first four frames of a stretch are not counted. The effects scene runs the real interaction code with following, chasing, clicks and music all on, and its cost is included.

- The two builds take turns in ABBA order, in fresh processes, pinned to whichever core was idlest just before the round.
- Times are thread CPU time per frame. Each cell is the median over rounds, with the lowest and highest round in brackets.
- The change is the median of the paired differences, with a range from a sign test, which assumes nothing about the shape of the noise. The ranges are wide enough that every p50 and instruction range in a run holds the true change together with at least 99% confidence. If a range includes zero, no change has been shown. Only p50 and instructions get a verdict. p95 and p99 rest on a handful of frames per round.
- User instructions come from `perf_event_open`. They hardly move on a busy machine, so they show small changes that the clock can't. They say nothing about cache misses or the kernel.
- Before timing, both builds draw every frame once and compare hashes. One differing pixel stops the run unless you pass `--allow-different`.
- The same pass copies only the damaged rectangles into a second image, as a compositor would, and counts frames where that image falls out of date. A candidate that leaves more pixels out of date than the baseline also stops the run. It also counts changed cells, meaning cells with at least one changed pixel. The damaged area is the union of the rectangles. Overlaps make their sum larger.

"Buffers" is how many buffers the frames alternate between. The wallpaper has two, but draws in the second only while the compositor still holds the first. The live tables show how often that happens.

## How the live benchmark works

`live.py` starts a headless Sway at the selected size and 60 Hz with the GLES2 renderer and private runtime and settings folders. The wallpaper runs at its default 30 fps with clear weather. The order of the variants reverses each round. Each runs in a fresh process and gets 1.5 seconds to settle. In the first round it is then paused through its settings file and measured again. Edit `VARIANTS` or pass your own, for example `bench/live.py old=581a892,KOI_RENDERER=cpu new=work,KOI_RENDERER=cpu`.

- CPU time is the kernel's own nanosecond count for the whole process, as a share of one core.
- Instructions per frame are user-space instruction counts divided by the number of wallpaper commits in that window. Both processes use the same denominator.
- GPU time is `drm-engine-*` in `/proc/PID/fdinfo`, counted once per DRM client. It runs from when a job is handed to the GPU until it finishes, so other programs using the GPU can inflate it.
- **Sway runs from a copy.** Distributions give `/usr/bin/sway` the `cap_sys_nice` capability, and the kernel then hides its `fdinfo`, which is easily mistaken for no GPU use. The copy also loses the raised scheduling priority that Sway takes with that capability.
- **Compositing is forced.** Alone on the screen, a full-screen wallpaper can skip compositing (direct scanout), and Sway then does no GPU work at all for shared memory. A bar or a window normally prevents that, so the tables use `WLR_SCENE_DISABLE_DIRECT_SCANOUT=1`. Pass `--scanout` for the other case.
- Frame intervals come from a small preloaded library, `trace.c`, which notes the time of each `wl_surface.commit` in shared memory. It also sees buffer use, releases and damage. `WAYLAND_DEBUG` would format and write out every request. The library's own mappings are left out of the memory figures. `--no-trace` turns it off to check its cost.
- The paused window starts one second after pausing. A zero means the CPU clock, the instruction counter and the context switch counts did not move at all.

## What to keep in mind

- This laptop was shared with other work. CPU time per frame rises when the other thread of a core is busy, so compare variants within one run, not across runs. The instruction counts are the steadier guide.
- Ranges in the live tables are the lowest and highest window. The default run has three windows per variant, so the median survives one disturbed window, but that is too few for a confidence interval. Use `--long` for a claim.
- The frame benchmark draws without pausing, so its caches stay warm. The live wallpaper sleeps between frames and pays more per frame.
- A headless output has no display scanout, cursor or other windows, and its frame timing comes from a timer.
- The live benchmark pauses through the settings. Freezing on battery uses the same code, but isn't measured here.
- `power.sh` has not been run on battery yet, so there are no power figures.

## Measuring power

`bench/power.sh` measures the battery's own gauge while the pond is paused, drawing through shared memory and drawing through Vulkan. It refuses to run on mains power. The wallpaper normally freezes on battery, so a private copy is pointed at an empty power supply folder and keeps moving. The figure is for the whole laptop. Read the difference from paused, and close other programs first. The amdgpu sensor is listed too, and on this laptop's chip it covers the CPU as well as the GPU.

## Sharing the machine

Measurements hold `~/.cache/koi-pond-bench/lock`, and builds don’t. Runs longer than a minute release it between rounds. If other projects have a benchmark lock, make that file a symlink to theirs. `make bench GUI=<wrapper>` runs the live part through a wrapper command.
