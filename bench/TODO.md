# Benchmark status

Works: `frames.py` on every C++ commit back to 3b10666, `live.py` on the C++ versions and the original Python one, and `power.sh` refusing to run on mains power.

Still to check:

- [x] `power.sh` end to end on a fake power supply folder
- [ ] `power.sh` stopping when plugged in halfway
- [ ] `frames.py 581a892 581a892` reports only noise, twice
- [ ] the default `live.py` run, twice, and how far the two runs differ
- [ ] `live-history.json` for the first Python and C++ versions
- [ ] the cost of the preloaded counter (`--no-trace`)
- [ ] whether Hyprland makes the wallpaper use its second buffer. It couldn't be nested in the private Sway, which
      offers xdg_wm_base 5 where this Hyprland wants 6, and it has no headless-only switch.
- [ ] `power.sh` on a real battery. Someone has to unplug the laptop.

Next: put the results in `bench/results`, run `bench/report.py`, and check the prose in README.md against them.
