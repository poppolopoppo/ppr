# Problems and blockers

## Material Maker native 1.8 CLI is unstable on this host

**Symptom:** `material_maker.x86_64 --export-material --target Blender ...` exits
with SIGSEGV (139) before loading the `.ptex`, or writes only
`<stem>_displace.exr` and hangs. The same minimal graph sometimes succeeds
(1 of 6 identical runs). A verbose run ends during resource loading, after
`parse_args.tscn`, before the graph is read.

**Evidence:**

- Known-good `tan_sandstone.ptex` exported all five maps once with an absolute
  output path; repeated identical runs crashed.
- Minimal `fbm2 -> Material` graph: 1 of 6 identical runs produced a map; the
  rest segfaulted.
- A fully connected card graph segfaulted before any file.
- Failures occur with:
  - native 1.8 and native 1.7,
  - `DISPLAY=:0` (XWayland), native Wayland, and Xvfb,
  - NVIDIA Vulkan and Lavapipe software Vulkan,
  - `--size 64/256/2048`,
  - fresh `XDG_DATA_HOME`/`XDG_CONFIG_HOME`,
  - empty and non-empty `export_paths`,
  - numeric and string graph names.
- Older 1.7/1.6/1.5 builds are stable at startup but only write the displacement
  map when the graph has only a height output; with all outputs connected they
  were not reliable either.

**Not the graph semantics:** the minimal graph contains one verified node and
one output. Node types were checked against 399 `.mmg` definitions. The failure
is in the exporter/startup path, not in an unknown node.

**Initial decision (superseded):** stop tuning the shipped binary and use the
deterministic Python renderer. That fallback produced the original 25-material
set and remains in `kb/generated/` as provenance; the full 66-material port now
uses community graphs through the patched CLI.

**Retry recipe if using the shipped binary:** use absolute input/output paths, a
fresh config, and a watchdog that stops after all five expected files exist. Do
not kill a run before it has written all files; a killed run often leaves the
next startup in a crashing state.

## Resolution — local patched 1.8 source works on Linux

**2026-12-07.** The shipped binary also keeps its 399 `.mmg` node definitions in
`nodes/` beside the executable. A standalone Godot runtime must see that
directory beside its own executable, or every graph node fails with
`Cannot create gen` / `Node not found`.

Using the exact pinned Godot **4.7.2.stable.official.ed1daf0bf**, Material
Maker tag `1.8` (`7d6daae3…`), and two source patches, the CLI now exports
cleanly on Linux:

- await the worker's `create_rendering_device()` and poll readiness before
  loading a graph;
- join `mm_renderer.stop_rendering_thread()` before `get_tree().quit()`;
- run on Xvfb with lavapipe to avoid the NVIDIA GLX teardown crash.

Evidence:

- `height-first-stack.ptex`: **10/10** consecutive runs, rc 0, five maps each.
- `tan_sandstone.ptex`: rc 0, five maps.
- `white_marble.ptex` (previously crashed): rc 0, albedo only (that graph only
  connects albedo).
- `rock.ptex` (previously crashed): rc 0, four maps.

Files:

- `tools/material-maker/setup_linux.sh`
- `tools/material-maker/run_export.py`
- `tools/material-maker/patches/0001-cli-render-thread.patch`
- `tools/material-maker/README.md`
- `tools/material-maker/evidence/2026-12-07-cli-gate.md`

All 66 installed materials are derived from CC0 community graphs through this
local CLI and packed by Forge. The 20 retakes use primary + donor channel
blends or spatial masks; no authored/procedural sets remain. The prior fallback
sets remain in `kb/generated/` as provenance.

## Native file dialogs / Wayland

The Flatpak GUI opened community graphs but the export dialog was a host portal;
not used for this KB. The Flatpak has been removed by the owner.

## License gaps

60 of 277 harvested materials have no license tag. They are read for technique
analysis only; all 66 shipped assets use CC0 sources.

## Community graph export failures and replacements

Eight mapped graphs failed or exported blank maps; each target was reassigned
to a distinct CC0 backup before the final gate/pack pass:

| target | failed source | failure | replacement |
|---|---|---|---|
| `coal` | `1619 Coal pile` | short-name maps are entirely black/flat | `698 Stylized Basalt Cliff` |
| `dolomite` | `403` | `input_init` render error, no maps | `213 Rock` |
| `phosphorite` | `738 Floating magma rocks` | autostop loop, no maps | `73 Interesting Rock` |
| `ruby` | `777 Ruby` | `material_unlit` has no Blender PBR export | `1654 Diamond` + red gem ramp |
| `steam` | `225 Aged Concrete Wall` | `input_init` render error, no maps | `643 Stylized Stone Rocks` + cloud remap |
| `pebbles` | `604 Rocky Path` | blank `Arti_*` maps | `405 Beach - Mayterials2022` |
| `polluted_ice` | `1193 Parallax Ice Cracks` | no usable export | `2008 Cracked Clay` |
| `diamond` | `776 Crystal` | `Invalid access to property 'files'`, no maps | `426 Ancient pedestal` |

The natural-material retake additionally superseded `405` pebbles with `478`,
`165` magma with `444`, and replaced the other eighteen flagged targets with
community primary + donor blends/masks; see `kb/retake-list.md`.

The import gate also had a QA hole: a missing channel was treated as a pass.
`check_channels.py` now records a violation for every missing albedo, normal,
roughness, height, AO, metallic or emissive map.

## Acceptance OOM under external GPU pressure (resolved)

During the natural-material retake, `--worldgen-acceptance` twice failed with
exit 14 while allocating the WorldLightingPass HRC interval buffer:

`device.createBuffer(...) ... ran out of memory (category=slang value=-2147024882)`
at `App.Renderer.WorldLightingPass.Transport.cpp:143/262`.

The failure reproduced at 1280×800 and 640×400. The host GPU is an 8 GB device
with about 1.2 GB free; another worktree's `app.game` process was holding about
1.2 GB. All three `--validate-worldgen` profiles passed throughout. After that
process exited (2.6 GB free), acceptance passed with rc 0 and peak texture
entries 376 (378 after the magma_rock addition). Keep this as an environment note: check free GPU memory and other
worktree game processes before treating an acceptance OOM as a content
regression.

## Legacy authored fallbacks contaminated community retakes

**Symptom:** retaken materials had community albedo/height but old authored
normal/AO maps; some roughness came from a different surface. The channels did
not describe the same features.

**Cause:** `force_fallback` cleared a channel and then loaded
`kb/generated/<id>` before deriving anything. The rejected authored retake maps
were still in that directory, so the importer silently reused them.

**Fix:** the authored retake map sets were archived to
`kb/archive/authored-retake/`; `import_community_maps.py` now has an explicit
legacy fallback allow-list for the original launch materials only. Retaken and
new materials derive missing channels from their final community height/albedo.
A cross-channel coherence gate and a post-pack DDS/source verifier were added.

## Stale build deployments

The canonical `assets/worldgen/default` pack was current, but the executable
sibling deployments (`out/build/clang-rel/game/worldgen/default`,
`out/build/clang-dev/game/worldgen/default`, `cmake-build-debug/game/worldgen/default`)
and transient `/tmp/opencode/water-rim.*` experiment copies were stale. The
release/dev/debug deployments were restaged from the canonical pack. The
`assets/worldgen/stylized` pack is separate (242 DDS) and was not overwritten;
propagate to it only with its own bindings and verification.

## GPU preview aborts after writing captures

`--worldgen-preview --worldgen-gpu-output DIR` writes all four PPM captures and
then aborts during shutdown with `Assertion failed: m_liveDeviceCount == 0` in
slang-rhi (`rhi.cpp:148`). The captures are complete and usable. The ordinary
`--capture-frame`, `--worldgen-acceptance`, and `--validate-worldgen` paths
exit cleanly (rc 0). This is an engine shutdown-order issue, not a texture
content failure; it was not changed.

## Round-3 parallax exports bake flat maps

`867` Stylized Frozen Cliff and `1226` Stylized Ice Formation ship parallax /
height stacks whose CLI export produces flat normal and displace maps (867
normal and displace were both constant; 1226 errored inside
`gen_material.gd:667`). `885` Shard FBM Noise, `777` Ruby and `311` Voronoi
shards fail export with the same graph errors, so the pool candidates that
looked usable by preview were unusable by map export and were dropped from
the audition.

`1730`, `545`, `1126` and `617` were recorded as export failures in earlier
rounds because their `.ptex` graphs had never been downloaded; after fetching
them through `/api/getMaterial?id=<id>` all four export cleanly.

## Crystal emissive mask is inert legacy data

`crystal` is on the legacy fallback allow-list, so its emissive texture still
comes from `kb/generated/crystal/crystal_emissive.png` while its albedo and
height come from `131`. The amethyst retake does not glow, so the descriptor
sets `emissive_strength = 0.0`; the packed ARH alpha therefore keeps the legacy
authored mask (values up to ~93) but the runtime multiplier is zero, so it
never contributes light. The generated record also keeps the legacy prior's
`emissive_strength` (0.35) for packing provenance, which is why the QA card
reports a masked emissive coverage. A future source swap should replace the
mask rather than re-enable the strength.

## Crystal's neutral emissive mask also affects the showcase sculpture

`showcase_violet_sculpture` reuses `arh_crystal`, `crystal.dds` and
`crystal_normal.dds`. With `crystal` at `emissive_strength = 0.0` the packer
writes a neutral ARH alpha for the shared texture, so the sculpture's own
emissive (`0.6`, violet) now covers its whole surface instead of the legacy
mask's patches. The sculpture is an intentionally emissive showcase prop, so
this is accepted; if a patched glow is wanted again it needs its own ARH set.

## Round-4 owner-named source exports

`278` Moon writes only EXR outputs (`278_albedo.exr`, `278_normal.exr`,
`278_displace.exr`, `278_emission.exr`) with no PNG variant, so the importer
cannot pick it up as-is. The albedo and normal were converted to PNG in the
candidate directory before import. `783` ground HxH style ships a flat
roughness map; the anhydrite recipe derives roughness from height instead of
falling back to a constant. Both conversions are recorded in
`kb/retake-list.md`.

The owner approved three CC-BY sources (`783`, `1416`, `720`) and one CC-BY-SA
source (`278`) for this round. Attribution is in
`kb/evidence/mm-port-credits.md`; the share-alike obligation covers the
`regolith` texture alone.
