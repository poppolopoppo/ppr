# Checkpoint 2 — explicit surface energy, revised four-story bed

**BLOCKED. Reject B.** Water–magma compression separation was approximately
0.000095623, below the required 0.0001. The seven engine gates passed.
Stopped before pressure. Large thin separations did not consistently
close; late magma deteriorated. A remains the accepted limiter plus
redistribution. The [combined patch](../final.diff) includes the isolated
experiment, not an enabled solver change. No renderer changes.

## Discrete energy and stability

[Chen, Kala, Marquez-Razon, Gueidon, Hyde & Teran, TOG 40(4), 2021](https://arxiv.org/abs/2101.12408)
vary interfacial energy, including the spatial dependence of its
coefficient. Here the slab thickness is absorbed into a constant line
tension. We implement an explicit, frozen quadrature approximation, not
their implicit thermomechanical solve, interface resampling, or contact-angle
model. Neither the [rejected SPH trial](../cohesion/README.md) nor a
curvature force is applied. [Brackbill et al.](https://doi.org/10.1016/0021-9991(92)90240-Y)
estimate a smoothed interface force; [Becker & Teschner](https://doi.org/10.2312/SCA/SCA07/209-217)
use particle attraction. Neither supplies this discrete energy variation.

1. In `fused0`, before any particle position writes, use the existing
   sparse bucket permutation. Require a quarter-area liquid with an
   explicit property index, opposed contacts inside the physical diameter
   (0.56418 cell, rounded down) and all neighbors within 0.75 cell in the
   same undirected 45° sector. Reject foreign material, other areas,
   coincident rows, bulk, endpoints and isolated drops. This approximates
   one-row sheets and filaments; it misses thicker sheets and sharp bends.
   There is no bond across a gap. It cannot certify void topology.
2. Approximate two exposed faces of one 0.5-cell sample by length `L=1`
   per unit slab thickness. For tangent `e` in `(1,0),(0,1),(1,±1)`,
   take every parallel edge `b=a+e` inside the particle's 3×3 stencil.
   With quadratic weights `w`, set `q=min(w_a,w_b)` and `Q=Σq`.
   The frozen length quadrature at deformed grid coordinates `x` is
   `A_p(x)=Σ (L q/Q) |x_b−x_a|/|e|`. At rest it integrates `L`.
   This is a local surface measure, not a reconstruction of total fluid
   perimeter. No surface energy scalar needs to cross to the CPU.
3. Vary `E=Σ σ A_p`, `σ=8` in solver mass/cell/time units (experimental,
   not a fitted real fluid constant). At the undeformed grid, the
   displacement-momentum contribution `−dt² ∂E/∂x_a` is
   `+dt² σ L q e/(Q |e|²)`; at `b` it is exactly opposite.
   Apply once, not five times, with the normal initial scatter. The
   later gathers, contact projection and existing K5 constraints remain.
   A central pair has zero net impulse and torque. Each component is
   passed separately through the signed checked fixed-point scatter;
   the axis and equal diagonal components preserve these cancellations.
4. With fixed-point quantum `u`, let `m*=q m_p−u`. Skip `m*<1e−5`;
   otherwise cap the pair magnitude at `0.00025 m*` before either sign.
   This is equivalent to reducing the frozen coefficient for that edge.
   Each node has at most two incident edges per sample; its contributed
   mass bounds `m*`. Summing the bounds limits the added grid step to
   0.0005 cell before contact, including overlap, up to float rounding.
   The additional relative displacement is ≤0.001 per unit edge. For a
   frozen length term its transverse stiffness is tension/edge length;
   the mass-normalized `dt²` Hessian has row-sum bound 0.001 at rest
   (two endpoint blocks per edge), below the isolated explicit oscillator
   limit of 4. This local CFL argument does not guarantee nonlinear
   stability or conserved total energy. Reclassification, APIC transfers,
   quantization, limiting and contact can change the result. No claim
   of exact whole-step momentum conservation.

## Exact captures

Both A and B use **52/40/28/16**, spawn +62 and 16-wide lamp at +84.
The [stager](stage.py) builds a separate snapshot executable with this
bed. It keeps the original CTest binary's calibrated two-story fixture
and assertions separate. K5, eight substeps, `dt=1/480`. At tick 180
the release game `.pprbasin` positions matched the corresponding headless
capture exactly for all 12,288 moving rows on each side.

Area in cells², A → B. `Void` = enclosed area, `long thin` = its subset
spanning ≥3 cells with area/span ≤1 cell, `largest` = largest component,
each averaged over four half-cell grid phases. These geometric probes
include wakes and terrain; they are not labels of physically unwanted
air. `Thin` counts particles with ≤2 neighbors inside 0.75 cell and
second-moment contrast >0.9. `Chain` is the maximum connected high-contrast
strand length in particles, counting groups of at least four.

| Liquid / tick | Void | Long thin | Largest | Thin | Chain |
|---|---:|---:|---:|---:|---:|
| Water 0 | 0 → 0 | 0 → 0 | 0 → 0 | 0 → 0 | 0 → 0 |
| Water 90 | 3.6875 → 3 | 0 → 0 | .4375 → .375 | 12 → 12 | 32 → 32 |
| Water 180 | 28.9375 → 29.25 | 0 → 0 | 1.0625 → 1.125 | 56 → 55 | 12 → 14 |
| Water 360 | 77.9375 → 72.4375 | 9.9375 → 8.4375 | 6.9375 → 8 | 107 → 106 | 14 → 10 |
| Water 660 | 83.8125 → 89.3125 | 8.1875 → 18.875 | 6.875 → 6.5 | 100 → 99 | 7 → 10 |
| Water 3480 | 91.5 → 85.25 | 8.875 → 10.625 | 7.9375 → 4.875 | 117 → 105 | 6 → 7 |
| Magma 0 | 0 → 0 | 0 → 0 | 0 → 0 | 0 → 0 | 0 → 0 |
| Magma 90 | 10.4375 → 10.5 | 4.75 → 4.75 | 1.6875 → 1.6875 | 26 → 26 | 30 → 30 |
| Magma 180 | 4.9375 → 4.75 | 0 → 0 | .5625 → .625 | 28 → 28 | 32 → 32 |
| Magma 360 | 177.1875 → 175.0625 | 0 → 0 | 74.25 → 73.9375 | 78 → 78 | 31 → 30 |
| Magma 660 | 20.1875 → 23.375 | 1 → 2.1875 | 1.625 → 1.8125 | 51 → 56 | 25 → 25 |
| Magma 3480 | 83.75 → 99.25 | 14.5625 → 24 | 8.6875 → 13.75 | 35 → 45 | 17 → 16 |

[Metrics](impact.csv) · [30 snapshot pairs](hashes.csv) · [square clearances](clearance.csv).
All 18 sand, clay and snow comparisons are byte-identical. Both liquid
seeds match. The old (184,72) square now intersects the raised second
splitter, so also check the translated open wake (184,78). Neither 3×3
square intersected any physical disk at any sampled tick. Minimum
centre-to-square clearance across A/B is 5.10813 cells. This checks
simulation geometry, not rendered pixel coverage.

## Contracts and cost

[Gate log](gates.log): fork, pachinko, contact, material (including
pool/no-hole), constitutive, schedule and adapter passed. Calibration
failed `Checkpoint.Gpu.Tests.cpp:2817`, water compression 0.99987332
versus magma 0.999777697. The 1e−4 floor dominated the measured transfer
noise. The gate uses an independent 8×8 quarter-area block, not the
repro map. No threshold changes. Full pressure unrun by stop rule.

[Nsight Systems Vulkan label query](nsys.json), RTX 2080, release P1,
1920×720, one run per side to 180. No extra GPU buffer or dispatch:
two existing sparse buffers bound to stage zero, extra local arithmetic
and atomics. Added persistent field storage **0 bytes**; register and
spill costs unmeasured.

| Label | A/B observations | A median/p95 µs | B median/p95 µs |
|---|---:|---:|---:|
| PBMPM.Fused0 | 194/233 | 63.31/78.67 | 153.89/749.54 |
| PBMPM.Fused1 | 232/225 | 93.01/111.90 | 94.72/274.14 |
| PBMPM.Fused4 | 223/209 | 118.50/578.54 | 118.72/622.40 |

Observed first-stage median +90.58 µs, 2.43×. Nested labels have
different sample counts; do not sum or extrapolate to tick time.
Both `nsight_compute_handoff` reports lacked `CUPTI_ACTIVITY_KIND_KERNEL`.
No hardware-counter attribution: Nsight Compute for CUDA, separate graphics
shader profiling for Vulkan. Linux Vulkan only.

## Replay

From `main` baseline `fb816633` plus the current lab and accepted changes,
matching Clang Dev and release builds. Stage into fresh directories.
`$NSYS` names the installed CLI. The [shader](surface.slang) is injected
only in B. Candidate shader SHA-256 across capture, tests and profile:
`4f2629f5f9ebf558d10e8a5bb9af26730e2e9c6dc96189a847a5cc98483a1edb`.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
r="$HOME/.cache/ppr-energy"
python3 "$e/energy/stage.py" "$r-A" engine.tests.app --baseline
python3 "$e/energy/stage.py" "$r-B" engine.tests.app
python3 "$e/energy/stage.py" "$r-game" game.tests
python3 "$e/energy/stage.py" "$r-ref" app.game --baseline
python3 "$e/energy/stage.py" "$r-rel" app.game
supp="$PWD/cmake/sanitizers/nvidia.lsan.supp"
for d in "$r-A" "$r-B"; do
  (cd "$d" && env LD_PRELOAD=libX11.so.6 VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING=1 \
    UBSAN_OPTIONS=halt_on_error=1 LSAN_OPTIONS="suppressions=$supp" PPR_PACHINKO_OUTPUT="$d" \
    ./capture --run-test app/matter_gpu/liquid_pachinko_impact --watchdog-timeout 0)
done
python3 -B "$e/cohesion/audit.py" "$r-A" "$r-B" --energy
for d in "$r-ref" "$r-rel"; do
  (cd "$d" && "$NSYS" profile --sample=none --cpuctxsw=none --trace=vulkan,vulkan-annotations \
    --vulkan-gpu-workload=individual --output="$d/timing" "$d/app.game" --display.width 1920 \
    --display.height 720 --worldgen-profile lighting_lab_repro --pixel-scale 1 --repro-ticks 180 \
    --capture-frame "$d/timing.png" --no-focus-throttle --auto-exit 90)
done
ctest --test-dir "$r-B" -R '^engine.tests.app.(particle_pachinko_gpu|matter_(fork_gpu|material_gpu|adapter|contact_gpu|schedule_gpu|constitutive_gpu))$' --stop-on-failure --no-tests=error -V
ctest --test-dir "$r-game" -R '^game.tests.element_calibration_gpu$' --stop-on-failure --no-tests=error -V
```
