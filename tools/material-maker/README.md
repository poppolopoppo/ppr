# Material Maker 1.8 on Linux — patched CLI setup

This directory contains a local, reproducible Material Maker 1.8 CLI setup that
exports on Linux without the startup/teardown crashes seen with the shipped
native binary.

## What was wrong

1. **External node library.** The shipped binary expects its 399 `.mmg` node
   definitions in `nodes/` next to the executable. A standalone Godot runtime
   must see that directory beside its own executable; otherwise every graph node
   fails with `Cannot create gen` / `Node not found`.
2. **Un-awaited renderer device.** `MMRenderer.initialize_rendering_thread()`
   started the worker and fired `thread_run(create_rendering_device)` without
   awaiting it. Buffer nodes created during graph load could ask for the local
   `RenderingDevice` before it existed, producing
   `shader_compile_spirv_from_source` on a null value and missing maps.
3. **Renderer thread not joined.** The CLI path called `get_tree().quit()`
   without stopping the renderer worker. On Linux this ended in a teardown
   SIGSEGV. On NVIDIA it can also end in a `libnvidia-glcore` / `libGLX_nvidia`
   shutdown crash.
4. **X11/NVIDIA teardown.** The shipped/native path also crashes in NVIDIA GLX
   cleanup. Running the CLI on Xvfb with lavapipe avoids that driver path
   entirely.

## The fix

`patches/0001-cli-render-thread.patch`:

- `multi_renderer.gd`
  - awaits the worker's `create_rendering_device()`;
  - exposes `is_rendering_device_ready()`.
- `parse_args.gd`
  - drives frames until the local `RenderingDevice` exists before loading a
    graph;
  - joins `mm_renderer.stop_rendering_thread()` before `quit()`.

The wrapper runs the patched source on a private Xvfb display with the lavapipe
Vulkan ICD and `LIBGL_ALWAYS_SOFTWARE=1`, which avoids the NVIDIA GLX teardown
crash. It uses the exact Godot **4.7.2.stable.official.ed1daf0bf** build that
Material Maker 1.8 pins.

## Setup

```bash
bash tools/material-maker/setup_linux.sh
```

This downloads Godot 4.7.2 and Material Maker tag `1.8` into
`tools/material-maker/work/` (git-ignored), applies the patch, and imports the
project resources once. It does **not** modify the installed
`/home/bek/Apps/material_maker_1_8_linux` directory.

## Export

```bash
python3 tools/material-maker/run_export.py \
  --graph kb/card_graphs/height-first-stack.ptex \
  --out /tmp/opencode/mm-export/height-first-stack \
  --expect 5
```

The wrapper starts Xvfb `:97` if needed, sets the lavapipe ICD, runs the CLI and
checks the expected maps. `--graph` can be repeated; `--size` defaults to 256.

## Verified

- `height-first-stack.ptex`: **10/10 consecutive runs**, rc 0, five maps each,
  fresh output directories.
- `tan_sandstone.ptex`: rc 0, five maps.
- `white_marble.ptex` (previously crashed the native exporter): rc 0, one map
  (albedo) because that graph connects only albedo.
- `rock.ptex` (previously crashed): rc 0, four maps (albedo, normal, rough,
  metal).
- Patch applies cleanly to a fresh `1.8` checkout
  (`7d6daae3c74c09720afe4138ce09699ab3591ce1`).
- Evidence: `evidence/2026-12-07-cli-gate.md`.

## Limits

- Lavapipe is slower than the NVIDIA device; use it for correctness, not
  interactive speed.
- A graph exports only the maps it connects; `white_marble` and `rock` are
  partial outputs by design, not failures.
- Steam initialization errors are harmless warnings from the source checkout.
- This is a **local patched source** workflow, not a repaired installed binary.
  Rebuilding the shipped executable would require a matching Godot export
  template and repacking; not done here.
- The 25 installed placeholder materials were generated before this fix and
  remain fallback-rendered. They can now be regenerated or compared against
  Material Maker output.
