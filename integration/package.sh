#!/usr/bin/env bash
# Run from the repository root on the build machine.
set -euo pipefail
make all
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
dir=$stage/koi-pond
mkdir -p "$dir/build"
cp install koi-wallpaper koi-lock libpond.so pond.toml pond.py terminal.py koi.py wallpaper.py fullscreen.py lockscreen.py LICENSE INTERACTIONS.md "$dir"
mkdir "$dir/integration"
cp integration/koi-pond* integration/README.md "$dir/integration/"
cp -R protocols "$dir"
cp build/koi-music "$dir/build/"
ln -s terminal.py "$dir/koi"

# Ship the pure-Python wheel intact, including its MIT licence. No pip at install time.
curl -fsSL --retry 3 https://files.pythonhosted.org/packages/bd/75/8539d011f6be8e29f339c42e633aae3cb73bffa95dd0f9adec09b9c58e85/tomlkit-0.13.3-py3-none-any.whl -o "$dir/tomlkit.whl"
echo "c89c649d79ee40629a9fda55f8ace8c6a1b42deb912b2a8fd8d942ddadb606b0  $dir/tomlkit.whl" | sha256sum -c -
cat > "$dir/README.txt" <<'EOF'
Koi Pond for Linux · Python 3.11 or newer

Run ./koi to play in a truecolour terminal. Space pauses and q quits.
Run ./install to install the player and wallpaper for your account.
Start ~/.local/bin/koi-wallpaper on Sway, Hyprland or another layer-shell desktop.
Run ~/.local/bin/koi-pond to change settings. See integration/README.md for more.
Run ./install --uninstall to remove the app and keep your settings.

https://github.com/Kxnar/koi-pond
EOF
archive="koi-pond-linux-$(uname -m).tar.gz"
tar -C "$stage" -czf "build/$archive" koi-pond
(cd build && sha256sum "$archive" > "$archive.sha256")
