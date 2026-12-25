# Benchmarks

```sh
make bench                    # working tree against 581a892, about two minutes
make bench BASE=<ref>         # against another commit
bench/frames.py <old> <new>   # CPU cost of drawing a frame
bench/live.py                 # the running wallpaper and the compositor
bench/power.sh                # battery draw, on battery only
```

You need Python 3.11+, the build dependencies and Sway. Nothing runs in your own session. Refs are exported and built under `~/.cache/koi-pond-bench`, so the checkout stays as it is. Every run saves its JSON there too. Pass `--out bench/results/NAME.json` to keep one here, then run `bench/report.py` to refresh the tables below.

## Drawing a frame

581a892 against itself. The two sides are the same program, so any change shown is noise.

<!-- frames-581a892-itself.json -->
<!-- end -->

## The running wallpaper

`shm` draws into shared memory, the default. `vulkan` is `KOI_RENDERER=vulkan`.

<!-- live-581a892.json -->
<!-- end -->

## Since the first version

The original Python and GTK wallpaper, the first C++ version, and 581a892.

<!-- live-history.json -->
<!-- end -->

## How the frame benchmark works

`frames.cpp` is compiled against each ref's own headers with the flags from that ref's Makefile. It calls `drawDamageWithState`, the function the wallpaper calls, at 1920x1080 and 30 steps a second. Each round draws five stretches of consecutive frames spread over one 68 second lap of the pond. The first four frames of a stretch are not counted. The effects scene runs the real interaction code with following, chasing, clicks and music all on, and its cost is included.

- The two builds take turns in ABBA order, in fresh processes, pinned to whichever core was idlest just before the round.
- Times are thread CPU time per frame. Each cell is the median over rounds, with the lowest and highest round in brackets.
- The change is the median of the paired differences, with a range from a sign test, which assumes nothing about the shape of the noise. The ranges are wide enough that every p50 and instruction range in a run holds the true change together with at least 99% confidence. If a range includes zero, no change has been shown. Only p50 and instructions get a verdict. p95 and p99 rest on a handful of frames per round.
- User instructions come from `perf_event_open`. They hardly move on a busy machine, so they show small changes that the clock can't. They say nothing about cache misses or the kernel.
- Before timing, both builds draw every frame once and compare hashes. One differing pixel stops the run unless you pass `--allow-different`.
- The same pass copies only the damaged rectangles into a second image, as a compositor would, and counts frames where that image falls out of date. A candidate that leaves more pixels out of date than the baseline also stops the run. It also counts changed cells, meaning cells with at least one changed pixel. The damaged area is the union of the rectangles. Overlaps make their sum larger.

"Buffers" is how many buffers the frames alternate between. The wallpaper has two, but draws in the second only while the compositor still holds the first. The live tables show how often that happens.

## How the live benchmark works

`live.py` starts a headless Sway at 1920x1080 and 60 Hz with the GLES2 renderer and private runtime and settings folders. The wallpaper runs at its default 30 fps with clear weather. Variants take turns in ABBA order, each in a fresh process that gets 1.5 seconds to settle. In the first round it is then paused through its settings file and measured again. Edit `VARIANTS` or pass your own, for example `bench/live.py old=581a892,KOI_RENDERER=cpu new=work,KOI_RENDERER=cpu`.

- CPU time is the kernel's own nanosecond count for the whole process, as a share of one core.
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
