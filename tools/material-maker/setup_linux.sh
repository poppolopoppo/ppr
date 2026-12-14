#!/usr/bin/env bash
# Set up a local, patched Material Maker 1.8 Linux checkout.
#
# This does not modify /home/bek/Apps/material_maker_1_8_linux. Everything is
# downloaded into tools/material-maker/work/ (ignored by git).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
work="$root/tools/material-maker/work"
mkdir -p "$work"/{state/data,state/config,state/cache,state/state}

godot="$work/godot/Godot_v4.7.2-stable_linux.x86_64"
if [[ ! -x "$godot" ]]; then
  echo "== downloading Godot 4.7.2 =="
  mkdir -p "$work/godot"
  curl -L --fail --retry 2 -o "$work/godot472.zip" \
    'https://github.com/godotengine/godot/releases/download/4.7.2-stable/Godot_v4.7.2-stable_linux.x86_64.zip'
  unzip -o "$work/godot472.zip" -d "$work/godot" >/dev/null
fi

src="$work/material-maker"
if [[ ! -d "$src/.git" ]]; then
  echo "== cloning Material Maker 1.8 =="
  git clone --depth 1 --branch 1.8 https://github.com/RodZill4/material-maker.git "$src"
fi

patch="$root/tools/material-maker/patches/0001-cli-render-thread.patch"
if git -C "$src" apply --reverse --check "$patch" >/dev/null 2>&1; then
  echo "== patch already applied =="
else
  echo "== applying CLI render-thread patch =="
  git -C "$src" apply "$patch"
fi

echo "== importing project resources (one-time; may take a minute) =="
env \
  XDG_DATA_HOME="$work/state/data" \
  XDG_CONFIG_HOME="$work/state/config" \
  XDG_CACHE_HOME="$work/state/cache" \
  XDG_STATE_HOME="$work/state/state" \
  "$godot" --headless --path "$src" --editor --quit >/dev/null 2>&1 || true

echo "== ready =="
echo "Godot:  $godot"
echo "Source: $src"
echo "Run:    python3 tools/material-maker/run_export.py --graph <graph.ptex> --out <outdir>"
