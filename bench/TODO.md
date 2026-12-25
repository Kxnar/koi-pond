# Benchmark status

Works: `frames.py` on every C++ commit back to 3b10666, `live.py` on the C++ versions and the original Python one, and `power.sh` refusing to run on mains power.

Still to check:

- [ ] `power.sh` end to end on a fake power supply folder, and stopping when plugged in halfway
- [ ] `frames.py 581a892 581a892` reports only noise, twice
- [ ] the default `live.py` run, twice, and how far the two runs differ
- [ ] `live-history.json` for the first Python and C++ versions
- [ ] the cost of the preloaded counter (`--no-trace`)
- [ ] whether Hyprland makes the wallpaper use its second buffer
- [ ] `power.sh` on a real battery. Someone has to unplug the laptop.

Next: put the results in `bench/results`, run `bench/report.py`, and check the prose in README.md against them.
