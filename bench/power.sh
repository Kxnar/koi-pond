#!/usr/bin/env bash
# Measure battery draw for the paused pond, the shared memory path and Vulkan.
# Unplug the laptop, close other apps, then run bench/power.sh. It takes about seven minutes.
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 bench/power.py "$@"
