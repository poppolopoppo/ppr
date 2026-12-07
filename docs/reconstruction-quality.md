# Hable reconstruction quality and 4× writer contract

## Quality panel

The [capture-based quality panel](../scripts/reconstruction_quality.py) uses
accepted frames. Its three measurements answer different questions.

### Reveal correctness

On the **first newly visible frame**, measure incompatible prior weight
before clamping and compare accepted scene-linear RGB with a matched
current-only RGBA16F render. Both checks are limited to the independently
defined reveal mask: incompatible weight must be zero and RGB must match
bit-for-bit.

To investigate stale glass across frames, replay two distinguishable **old**
pane colours followed by identical post-reveal inputs. Match exposure and
other post state, camera, phase, geometry, D32 and eligibility across arms;
verify the current inputs match from the reveal onward. Locate the worst
old-colour-dependent display pixel and trace its resolve inputs, accepted
prior and weight, pre-CAS RGB and every neighbour used by CAS at that pixel
through final display. This distinguishes a surviving history contribution
from sharpening a neighbouring difference. The archived Hable/current-only
pair did not vary old pane colour and cannot establish that dependence.

### Spatial accuracy and settling

For a fixed cut, same-depth reveal or pan stop, use an **independent dense
visible-scene reference** integrated over the same logical footprints and
passed through matching post settings. Report the first accepted frame's
peak channel error and affected-pixel counts, the worst pixel and channel
over the observation window, and the first complete four-phase cycle
within tolerance. If a later frame regresses, report that too. Without the
dense reference, accuracy and settling are **unmeasured**.

Accumulated-versus-current-only and candidate-versus-Hable differences are
labelled diagnostics. The P3 reveal had zero incompatible prior and zero
FP16 mismatches on 3,168 newly visible logical pixels at A5. The first
display difference from current-only peaked at 2 codes (906 changed pixels,
zero over tolerance). **phase-2 peak difference from current-only: 120 codes;
later spatial accuracy and settling not established.** The current-only arm
continued to suppress history after A5, when Hable could reuse the new scene.

### Held stability

Score the actual final display bytes with CAS on, over the whole unmasked
`[530,839) × [255,553)` rectangle at 1280×720, accepted frames **65–128**.
Both maximum per-channel range **≤2** and maximum consecutive per-channel
step **≤2** must pass. Keep optical, solid and gas residuals in this score.
No reference is needed; agreement with a same-phase endpoint cannot
substitute for the range and consecutive step.

### Running the panel

```shell
python3 scripts/reconstruction_quality.py \
  --held held-capture --tolerance 2 \
  --dense fixed-cut cut-capture dense-cut-reference 1 1 128 \
  --diagnostic current-only same-depth-reveal reveal-capture reveal-current 5 5 12 \
  --diagnostic candidate-versus-Hable pan-stop candidate-pan hable-pan 89 89 105 \
  --reveal first-reveal.npz
```

After the case name, each pair has an actual capture directory, reference
directory, first accepted sequence, matching reference sequence, and
inclusive end sequence in the actual capture. Dense pairs need at least one
complete phase cycle; diagnostics need the event frame and its next four
accepted frames.
Keep the camera (including jitter phase), content, lights, exposure, bloom,
CAS, pixel scale and presentation crop matched; end a pan-stop segment before
the next intentional move. Use `frame-NNN.png` and `frames.csv` as in the
existing captures. The CSV supplies `sequence`, `phase`, `width`, `height`,
`pixel_scale`, `joint_tick`, `terrain_revision`, and `reset`. When
`lighting.csv` is available for both arms, the panel also matches the
camera and sky receipts. Only pass `--dense` when the reference is
independently sampled and integrated at the target scale; the receipts
describe that target footprint. Legacy `--pair` is an unspecified diagnostic.

The first-reveal `.npz` consists of `newly_visible` (logical `H×W` bool),
`incompatible_prior_weight` (logical `H×W` float), and `current_fp16` and
`accepted_fp16` (raw `H×W×3` uint16 RGB words). Produce the reveal mask from
geometry or visibility ownership, never from observed RGB differences.
Missing display or provenance evidence stays unmeasured. The panel runs on
captures; normal rendering does not read back images or run a second mode.
The command reports verdicts in the panel. Its exit status distinguishes
valid from invalid evidence, not pass from fail.

## The 4× writer contract

For each covered **native sample**, write down four answers:

1. **RGB:** Which contributions survive, and is their colour a replacement
   or a premultiplied over operation on live destination RGB? Apply coverage
   and material opacity once. Slab RGB that already includes transmitted
   artwork is a finished shade for that sample.
2. **D32:** Which surface owns depth if the fragment passes strict ordering?
   RGB contribution alone does not grant depth ownership. Zero contribution
   or an occluded fragment changes neither target. A partial actor or particle
   layer cannot claim depth across its uncovered area. The terrain apron
   is a physical sheet with its own positive-coverage depth rule.
3. **Reprojection:** Which visible surface can be followed into the accepted history?
   Scene alpha carries provenance separately from the opacity needed by
   blending. Ordinary static samples carry `1`; slab optics can carry `2`
   or `3`. Preserve destination alpha when a static apron blends over
   surviving destination RGB. A genuine full known-opaque replacement
   establishes `1` because it erases the prior destination. Moving actors
   still clear legacy eligibility. Solid, liquid and gas particles use the
   shared motion attachment for their surviving samples. A record carries
   the displacement in unjittered resolved pixels, visibility depth and
   confidence, or identifies a current surface without a prior match.
   Positions are matched to the last accepted resolve, including across
   held or skipped publications.
4. **Coverage:** Exercise zero, partial and genuinely full coverage separately.
   Check positive fractional coverage near one as partial. Opacity, geometry
   coverage and eligibility are not interchangeable.

The slab apron applies those rules as follows. The admitted passes in
[`grid_slab.slang`](../assets/shaders/grid_slab.slang) and
[`GridPass::ensureSlabPipeline_`](../lib/engine/app/renderer/App.Renderer.GridPass.Slab.cpp)
have distinct RGB/depth/alpha outcomes:

| Apron contribution after strict depth test | RGB | D32 | Scene eligibility |
|---|---|---|---|
| Zero | Discard; preserve destination | Preserve destination | Preserve destination |
| Partial, including near-full and mixed optical | Premultiplied live-source over live destination | Apron sheet depth for the surviving sample | Preserve destination alpha exactly |
| Genuine full, ordinary opaque replacement | Source replaces destination | Apron sheet depth | Write exact `1` |

[`reconstructTemporal`](../assets/shaders/hable_temporal.slang) selects all
four residue stencils in production. A legacy stencil uses the original
alpha eligibility and foremost covered D32 hit, or the backdrop plane.
A motion-aware stencil follows a representative visible surface and reduces
history weight when its native samples disagree. Accepted visibility is
stored alongside resolved colour, so newly exposed background does not
reuse a departed contributor's colour. Keep the 1× pixel-debug control
unjittered and history-free.

### Reusable conformance fixture

Use the existing
[`Gpu::Fixture`](../lib/engine/tests/app/App.Reconstruction.Tests.cpp)
raster test harness. The leaf
`app/reconstruction/gpu/gpu_slab_apron_blends_live_scene_and_writes_depth`
is the reference use: seed an ordinary background (`a=1`, clear depth) and
a differently coloured ineligible actor (`a=0`, covered depth); load
those attachments, invoke the real writer, and read back scene RGBA and
D32 **per sample**. Its uncovered, partial, near-full and mixed optical
seam witnesses keep the apron outcomes separate. The exact-full chord
witness compares RGB, eligibility and D32 over both destinations.

When touching another writer, reuse this setup with its draw callback.
Use contrasting RGB and depths for both destinations. For each coverage
row above, check RGB in FP16 tolerance, D32 ownership (including a nearer
occluder and a strict tie), and exact eligibility independently. Full
replacement must give the same result over both destinations; zero
coverage must retain all their words. Follow with the existing resolve
fixture if eligibility changes: one surviving non-one tap must force
current-only; ordinary mixed depths alone must still be admitted.
Refresh only the affected writer's cases when touching it.
