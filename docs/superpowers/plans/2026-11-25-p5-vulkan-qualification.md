# P5 — Vulkan Lighting Lab overlay qualification

## Production CLI smoke: declared checks

From `out/build/clang-dev/game`, using the staged stock Lighting Lab and the
default camera, run once for each of `off`, `probes`, `source`, `scatter`,
`transport`, `sigma`, `ownership`, `occupancy`, and `ch_ac`:

```sh
./app.game --worldgen-profile lighting_lab --world-light-diagnostic=<mode> \
  --capture-frame <evidence-dir>/<mode>.png --auto-exit 60
```

An exit code of 1 is accepted only for the known driver LeakSanitizer report
after the PNG is written; crashes and other sanitizer failures fail the smoke.
No debugger, profiling mode, private assets, or manifest checks are used.

Compare the same crop of every PNG (omit the first 48 rows, first 74 columns,
and last 8 columns for UI). A pixel is lit if any RGB byte is at least 4;
a pair changes a pixel if any corresponding RGB byte differs by at least 4.
Compare every enabled mode with `off` at its listed difference threshold,
and each enabled pair at the smaller of its two thresholds. A lit RGB bin
quantizes each channel in steps of 4 and must contain at least 16 pixels.

| Mode | Min. lit pixels | Min. changed pixels | Expected dominant signal |
|---|---:|---:|---|
| `off` | 4096 | — | Ordinary scene, ≥16 populated lit RGB bins |
| `probes` | 4096 | 4096 | Spatially varying angular mean, ≥8 populated lit RGB bins |
| `source` | 64 | 64 | Spatially varying emission, ≥2 populated lit RGB bins |
| `scatter` | 64 | 64 | Spatially varying scatter, ≥2 populated lit RGB bins |
| `transport` | 512 | 512 | Black, amber, and violet transport classes |
| `sigma` | 512 | 512 | Spatially varying optical depth, ≥2 populated lit RGB bins |
| `ownership` | 512 | 512 | Black, white, and cyan role classes |
| `occupancy` | 512 | 512 | Black and white, with cyan for receive-only where visible |
| `ch_ac` | 256 | 256 | Spatially varying AC, ≥4 populated lit RGB bins and ≥128 heat-gradient pixels |

For categorical modes, require ≥98% of the crop to match the mode's palette
(±3 codes per channel) and ≥16 pixels for each required class. The CH AC
gradient has green = 0.35 × blue in linear light (absolute tolerance 0.008
after decoding sRGB, blue ≥0.01). These checks identify the requested mode
from rendered output rather than from its command-line text.

## Production CLI results

The default camera was sufficient. All nine stock Lab runs wrote a 1280×720
`BGRA8UnormSrgb` final frame, then exited with the same known LeakSanitizer
report (14,231 bytes in 23 allocations). None crashed or reported a different
sanitizer failure. Captures are the original PNGs; console logs are retained
under `out/diagnostics/p5-overlays/cli/`.

| Capture | Lit pixels | Lit RGB bins | Changed vs. `off` |
|---|---:|---:|---:|
| [`off`](../evidence/2026-11-25-p5-lighting-lab/off.png) | 518,004 | 3,087 | — |
| [`probes`](../evidence/2026-11-25-p5-lighting-lab/probes.png) | 445,793 | 2,337 | 512,707 |
| [`source`](../evidence/2026-11-25-p5-lighting-lab/source.png) | 1,458 | 12 | 517,989 |
| [`scatter`](../evidence/2026-11-25-p5-lighting-lab/scatter.png) | 2,719 | 29 | 517,989 |
| [`transport`](../evidence/2026-11-25-p5-lighting-lab/transport.png) | 15,841 | 2 | 518,048 |
| [`sigma`](../evidence/2026-11-25-p5-lighting-lab/sigma.png) | 15,841 | 39 | 517,769 |
| [`ownership`](../evidence/2026-11-25-p5-lighting-lab/ownership.png) | 15,860 | 2 | 518,024 |
| [`occupancy`](../evidence/2026-11-25-p5-lighting-lab/occupancy.png) | 15,858 | 2 | 518,024 |
| [`ch_ac`](../evidence/2026-11-25-p5-lighting-lab/ch_ac.png) | 434,914 | 145 | 519,667 |

All **36/36** pairs passed. The closest was ownership versus occupancy
(1,248 changed pixels; minimum 512). Transport had 789,215 black,
3,358 amber, and 12,430 violet pixels. Ownership had 789,196 black,
14,588 white, and 1,219 cyan pixels. Occupancy had 789,198 black,
15,788 white, and 17 cyan pixels. CH AC had 430,843 heat-gradient pixels.
See the [full difference matrix and PNG hashes](../evidence/2026-11-25-p5-lighting-lab/differences.json).

Reproduce the analysis from the repository root (Python with NumPy and Pillow):

```sh
python scripts/qualify_p5_lighting_overlays.py \
  docs/superpowers/evidence/2026-11-25-p5-lighting-lab \
  --output /tmp/p5-differences.json
```

## Mode-to-renderer witness

`Game.Config` resolves the CLI name through `lighting_diagnostic_domain`;
`TurboLarbin::noteLightingPostStartup` passes the resolved selection to
`ApplicationEditor`. Stage C submits `GridPass::renderWorldLightingInspection`
only on a fresh, lighting-armed picture with an available publication and a
non-`off` selection. `WorldLightingPass::encodeInspection_` writes the numeric
mode into `g_inspect.m_diagnostic`, which selects `fragmentInspect`'s branch.
The final surface capture includes this draw and the subsequent native UI.

`editor_inspection_stamp_matches_submitted_world_camera_and_revision` checks
the mode on each submitted C-stage stamp and compares the full resolved,
fill, source, medium, role, and accepted fine-CH buffers byte-for-byte across
all enabled draws of a held publication. It also verifies that `off` presents
without stamping. The held-publication fixture reads terrain, particle, and
empty role words from production projection, as well as medium emission
against the published source word. The independent material draw verifies
emission, scatter, sigma, the three transport classes, role versus occupancy,
and fourth-order heat without a first-order tick.

## Validation

Linux `clang-dev` built `engine.tests.app`, `app.game`, and `game.tests`.
The four affected CTest entries passed (`world_lighting_material`,
`world_lighting_settlement`, `game.tests`, and `game.tests.lighting_lab`).
Format fix, format check, and touched-file semantic style each exited 0.
The routine matrix passed **58/58** (940.09 s); Vulkan GPU validation
passed **15/15** (841.77 s). Logs are under `out/diagnostics/p5-overlays/`.
DXIL/D3D12 was not run. This phase did not modify or rerun P4 performance
qualification.
