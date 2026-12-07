# Shared MSAA scene motion for temporal reconstruction

## Goal and scope

Give Hable usable history for moving live particles. A stationary camera must
still track moving solids, liquids and gas, and frozen live liquid should retain
history across the four jitter phases. Preserve the existing MSAA×4 sample
positions, opaque-depth tests, coverage, RGB blend order and optical shading.
Keep the 1× pixel-debug path as it is.

The shared interface is for any scene writer. GridPass particles are the first
moving producer; rigid actors can adopt it later and keep their current
eligibility behavior in this change. Separate translucent history, other
TAAU/STF/STBN work and the live translucency flash investigation are out of
scope.

## Approaches

- **Selected: one motion record per scene MSAA sample.** Track one visible
  contributor and reduce the history weight where the visible contributions
  disagree. This preserves current composition and gives other scene passes
  the same interface.
- Separate translucent and background history could track both contributors
  through refraction. It would require separate colour, visibility and
  temporal composition; it is unnecessary for the first shared interface.
- Colour-independent velocity averaged over a scene pixel would be cheaper to
  sample, but can mix foreground and background motion before Hable knows
  which original samples contributed.

## Scene sample contract

`ReconstructionPass` owns a motion attachment on each temporal scene slot.
It matches the guarded scene raster, MSAA pattern, viewport and sample index
of colour and D32. Hable reads it at the original seven stencil addresses,
without an intervening hardware resolve. Depth and RGB keep their current
bindings, tests, blending and write masks. Only colour is blended; a motion
record is replaced atomically by the fragment that owns it. A depth-only draw
cannot change it.

| State | Meaning |
|---|---|
| Camera only | The existing world hit or backdrop plane supplies camera motion. The clear default uses the legacy colour/depth interpretation. |
| Explicit correspondence | A writer supplies `previous - current` in **unjittered resolved pixel units**, the contributor's current and expected previous positive view depths, a surface key and a confidence. Zero is valid. |
| Unmatched | There is a current contributor but no usable previous mapping. Publish its current surface key and depth when known so it can be reused by the next frame. |

Use the exact sample hit for both projections. Remove the respective camera
jitter and account for scene guards and the half-rate raster. Translating
the current hit by the matched contributor's world displacement before
projecting it through the accepted camera supplies the previous hit for
particles. A future actor writer can instead transform the same local surface
point by its previous model matrix. Hable applies the decoded displacement
to the **output centre**. The stationary-camera shortcut applies only to
camera-only reprojection.

A surface key distinguishes backdrop, static geometry and particle
contributors, including particle material and draw class. Stable IDs match
positions; a liquid region's history key does not change just because its
nearest contributing particle changed. This first version has no persistent
liquid region identity: coincident regions of the same material and depth
remain ambiguous when motion and coverage cannot distinguish them. Scope keys
to the history's world and pipeline interpretation. The scene slot also
records the serial of the accepted history used to produce its vectors.

The attachment needs signed subpixel motion, two depths and explicit state,
key and confidence. Start the layout check with one typed 32-bit RGBA
integer MRT (two FP32 motion words, two packed FP16 depths, packed metadata);
choose the physical layout in the plan after checking 4× render-target and
shader-read support and independent attachment writes on Vulkan and D3D12.
Do not silently remove motion on either backend. The reference layout costs
64 bytes per scene raster texel per slot: about 6.3 MiB at 427×240, or
18.8 MiB for three slots before guards, allocation padding or compression.
Resolved visibility and particle snapshots add to that cost.

## Particle producer and visibility

Use the exact packed rows selected for rendering, including retained and
released publications. For the solid/liquid body, carry the winning row
from the existing label/front-depth selection. Derive local translation
from matched, same-label taps using the surface reconstruction footprint;
reduce confidence for unmatched support or inconsistent displacements.
The minimum-presence marker uses its own row and hit. The body and marker
still shade and test against the copied opaque depth independently. If both
survive, the one with the larger visible premultiplied coverage supplies the
sample's vector; a tie consistently favors the body. Gas uses the direct
particle row and its surviving sample hit. Radius, shape, opacity, normal
and refraction changes are shading or deformation residuals, not solver
translation.

For translucent overlap, use the last visible layer in the existing blend
order. Cap confidence by that layer's share of the final sample to account
for surviving destination RGB without sampling the active render target.
An optical hit uses its own view depth even when D32 contains the surface
behind it. Refraction and transmitted background have only an approximate
match under one vector. Write or supersede the record at the same sample
and visibility decision that changes RGB. A fragment that contributes zero
leaves the previous record intact. An opaque replacement clears or replaces
it. A partial static apron writes a camera-only mixed record using the
apron hit; a later gas draw can supersede it with its own mixed record.
Keep slab provenance tags and eligibility for existing slab paths; retain
legacy invalidity for writers that cannot describe their motion. A visible
particle no longer clears history eligibility merely because its
publication is live.

## Accepted history and resource lifetime

`GridPass` owns immutable GPU snapshots of full-precision drawn particle
centres and their stable-ID metadata. Reuse an exact snapshot when the same
publication is drawn again. Match the current rows against the snapshot
associated with the last accepted Stage B history, with the existing
stable-ID order (same-row fast path and lookup by full 64-bit ID when row
positions change). Resolve that correspondence once per row/baseline,
outside the fragment loops, on the GPU. Use world and particle lineage
alongside the ID, and reject incompatible material/draw-class changes
locally. Do not retain obsolete solver views or use the packed half2
per-step displacement as temporal motion.

- A scene candidate retains its exact snapshot and baseline serial. Stage A
  acceptance protects these resources but cannot advance the motion baseline.
- Stage B acceptance promotes that scene's snapshot together with its
  history image, camera and phase. A rejected scene or resolve leaves the
  previously accepted pair in place. Stage C has no role in this decision.
- When a delayed scene was encoded against a different accepted serial,
  disregard only the stale explicit vectors for that resolve. Keep
  camera-only reprojection where valid and publish the new scene's current
  surface records and snapshot so the next scene can match it.
- Repeated publications have exactly zero particle translation against the
  same accepted publication; the camera can still move. Skipping one or
  more publications uses the full accepted-to-current delta. A newly
  appearing ID is unmatched; a disappeared contributor may expose a
  background with no compatible history at that location. Absent or skipped
  particle draws do not promote a snapshot for content that was never drawn.
- Keep current camera/world/layout cut behavior. Handle live/released
  publication changes through local correspondence when the rest of the
  history key is compatible. Do not match across world/device lineages.
- Keep owners through their last queue use via the existing scene/fence
  retirement and quarantine boundaries. Snapshot reuse must never overwrite
  data referenced by an accepted history or an in-flight scene. Bound saved
  snapshots to the accepted history and active scene/retirement slots;
  no CPU readback or GPU-wide wait in normal rendering.

## Temporal resolve

Leave Hable's spatial stencil and colour clamp intact. In a motion-aware
stencil, select one representative visible surface from the strongest
sample support, preferring the nearer surface on ties. Current visibility
determines which surface the output follows, even when that surface has
no previous mapping. Compare motion and provenance before weighting;
do not average vectors across incompatible contributors. Scale the
existing history contribution by compatible sample support and by the
representative's share of the composite. An unmatched neighbor or a
non-dominant moving tap does not cause an entire stencil to reject history.
Use the existing static foremost-depth/backdrop path for an entirely
legacy stencil.

Ping-pong resolved visibility metadata with resolved colour under the
same accepted role. Record current surface key, depth and mixed support
even when the current frame cannot reuse history. At the reprojected
coordinate, compare previous visibility with the predicted previous
surface. Reject incompatible contributors and depth-separated
occluders, using phase-tolerant depth checks for motion-aware samples.
Give compatible in-bounds history taps their bilinear weights and
reduce total history influence for incompatible taps; no eligible
contribution or an out-of-rectangle footprint uses fresh colour.
Preserve the existing pure-static silhouette behavior without a new
hard per-tap depth gate. Consult prior motion-aware visibility when a
sample becomes static again, so exposed background cannot pick up the
departed liquid or gas.

## Acceptance evidence

- GPU readback of a moving particle at a fixed camera must find and blend
  the known displaced prior history. Verify direction, units and nonzero
  motion against deliberately distinguishable same-coordinate history.
  Exercise solid, liquid and direct gas writers.
- A frozen live liquid pool must use valid zero translation and show less
  four-phase resolved variation than the current spatial-only path. Check
  jitter with a static camera and a camera pan. Run the existing
  [held-stability gate](../../reconstruction-quality.md#held-stability)
  with CAS on: the unmasked 1280×720 panel crop, accepted frames 65–128,
  maximum display-code range and consecutive step both ≤2. Report the
  seed-42 P3/P1 diagnostics separately. If the full path misses the gate
  with verified correspondence, report the residual and the unmet gate.
- Exercise skipped and repeated publications, row insert/remove or remap,
  spawn/despawn, ignored stale solver views, rejected and delayed resolves,
  live/released handoff, world/camera cuts and fence-protected resource reuse.
- Test mixed MSAA edges, marker-only coverage and body/marker visibility;
  verify 4× per-sample RGB, D32, optical coverage, late slab/gas overdraw,
  and the 1× output against the existing composition. Include a moving
  foreground that exposes a static sample, and a static silhouette with
  no particles. On an independently masked newly visible region, use the
  existing reveal check for zero incompatible prior weight and bit-exact
  agreement with current-only RGBA16F.
- Compile changed Slang entries for SPIR-V and DXIL. Verify runtime
  shader/pipeline creation, bindings and readbacks on native Vulkan and
  D3D12 where available. Record native Windows validation if outstanding.
- Inspect matched close-up captures of the Lighting Lab and Hollows liquid.
  For cost comparisons use uncapped Vulkan Lighting Lab at actual
  2560×1440/P3; verify 427×240 scene and 854×480 resolve. Use the DeepSeek
  profiling lane and archive the capture commands, reports and
  `nsys analyze` results. Measure the added snapshot, surface motion and
  Hable work as well as end-to-end frame cost.
