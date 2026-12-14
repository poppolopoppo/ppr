# Water character first — reassessment, no solver edit

**Correction:** [Pitch-scale contact and measured order](../lattice/README.md)
supersedes the packing interpretation, ranking and proposed half-pitch trial.
The character gate remains mandatory.

**O is the reference. L and C are critical regressions.** The earlier
hole-based acceptance missed a loss of motion. The user judged the three
live binaries; the quantitative evidence below uses the existing 52/40/28/16
`lighting_lab_repro` snapshots, not a new run or a replay of the remembered
WGSL build. The tree is now O. Shader references to rejected mechanisms
below refer to the archived L/C runtimes, not current production files.

## Attribution

The water change is the **post-constraint limiter**. O uses `fb816633`
solver and fork, L disables only redistribution in C. Water is 0.01 viscosity,
relaxation 1; magma 2 and 0.5 (`game/colony/MatterRuntime.cpp:76–81`).
`assets/shaders/pbmpm/solver.slang:627–686` requires viscosity >1 and
area exactly 0.25 on the **final gather**, not every `fused1` dispatch.
It moves against the mass centroid, gated by support, without adding the
shift to the carried displacement (`fork_core.slang:495–540`). Water
cannot enter it. L and C have **identical full 24-float water rows for
all 3,072 IDs at all 21 ticks**. That excludes redistribution as the cause
here, not as a potential influence in a different mixed-material scene.

`fork_core.slang:162–176` first removes `ν sym(D)` and corrects the trace.
Write `S=sym(D)−tr(D)I/2`. `solver.slang:697–733` then subtracts
`b S`, where `b=0.5 smoothstep(.00225,.0045,|S|principal)` for liquids
of area ≤0.25. For pure planar extension or symmetric shear at saturation,
the scatter keeps **0.99 × 0.5 = 0.495** of the input mode instead of
0.99. The local affine energy of that mode scales as the square: only
one quarter of the corresponding O scatter contribution. This is not
a whole-step energy factor. Each node sees `w m (d + D r)`; changing
`D r` changes surrounding particles' next **translations**, including
particles on the moving side of a nearly stationary contact. The effect
repeats across K5 and eight substeps, with a new gradient each time.
Preserving the instantaneous trace, spin and centre displacement does
not preserve a jet. Water spreads sideways less, stays near obstacles
and drains in coherent falling columns. This looks viscous; there is no
new elastic spring, stored liquid shear stress, adhesive force or wall
friction law. The ablation isolates the intervention, not every local
energy-loss pathway.

## What the two solvers actually constrain

Paths below refer to `docs/prototype.wgpu` and `assets/shaders/pbmpm/`.
The WGSL branch is **off at line 56**. Its parameter values and dynamics
in the remembered build are unknown. Its seed and units are not a matched
PPR experiment. The following is code evidence, not a measured prototype ablation.

1. **Storage, not collision.** Lines 6966–7057, 7377–7494,
   7563–7589, 7859–8040: four `custom.dt/4` cycles, each with advection,
   density, integration and enabled XSPH, alternating pair buffers.
   Each destination gathers advected rows from 3×3 cells, step ≤0.99,
   accepts `floor(position)==id`, and reduces arrivals into **at most two**
   variable-mass representatives. `any(m < reverse(m)*10)` is true for
   any nonempty ordinary pair, so it effectively picks the lighter slot
   (first on ties), not generally the nearest. Position and velocity are
   mass-weighted. A lone mass ≥2 is divided into integer halves; a mass
   of one can remain alone. Coincident positions get a position-seeded
   dispersion and perturbed velocities, subject to `custom.dispersion`.
   Local positions are clamped and quantized to 8 bits, velocities to signed
   16 bits, masses saturated to 16 bits. A merge preserves linear momentum
   before these operations but erases relative kinetic energy and can lose
   angular momentum. The split perturbation need not conserve either.
   No arrival means no filling. Two slots do not bound cell mass or impose
   non-overlapping disks. This mechanism continually repairs sampling
   *inside occupied cells*, not a crystalline lattice or surface tension.
2. **Crowding, decisive for local resistance to overlap.** Radius 0.5,
   boundary target 0.55, kernel scale `h=2r=1` cell, **not** two cells.
   `liquidDensitySPH` and `particlesLiquidDensity` (7592–7634) add the
   other slot and both slots of each surrounding cell in a 5×5 window,
   using a Gaussian with no radial cutoff there. Force gradients have
   support `q<2` (378–420), but force traversal is 3×3 plus the mate
   (7725–7762). Lines 7642–7690 use `5 max(ρ/ρ₀−1,0)/max(ρ²,ε)` as
   pressure coefficient, gamma 1, with a separate pressure scale and
   optional spike term. This is compression-only, no tensile restoration
   of an empty gap. At exact coincidence the spline gradient vanishes.
   Density reads neighbours from fixed buffer **1** at 7627 even when
   the centre reads 0 in cycles 2 and 4. Do not port it as a clean SPH
   reference.
3. **Viscosity, important for character, not a packing invariant.**
   Lines 7676–7689 use only approaching pairs (`min(0,Δx·Δv)`); the
   usual distance denominator is commented out. Lines 7789–7850 mix
   neighbouring velocities by mass/kernel/density, skipping the same
   cell, clipping the correction before `custom.xsph`. There is also
   exponential damping and a speed cap. These dissipate or smooth motion;
   they cannot guarantee spacing. The active `*f += select(*f, *f+…, …)`
   at 7507 doubles the accumulated force even without a mouse click;
   gravity is added before division by mass. Numerical coefficients are
   not directly transferable.
4. **Contact, decisive for literal rebound.** WGSL 7494–7543 pushes
   centres with distance <0.5 toward 0.55 along `mapGrad`, and reflects
   inward speed with `v'ₙ=−e vₙ`. PPR projects approaching nodal motion
   (`solver.slang:285–375`) and sweeps/reconstrains both transport and
   carry at contact (`terrain_motion.slang:100–119,430–513`). Terrain
   friction at `solver.slang:279` is sand-only. O's apparent bounce comes
   from flow redirection and pressure, not an explicit restitution knob.
   These boundaries differ between solvers but are common to O/L/C.
5. **Transfer and compression.** PPR has particle-local `liquidDensity`
   (volume-ratio-like `J`), not a pair-density or spacing constraint.
   `solver.slang:619–669,721–738` gathers nodal displacement and its
   affine moment over 3×3 quadratic weights. Density feedback uses
   `Vₚ=Σᵢ wᵢₚ Σq wᵢq Vq` from aggregate deposited reference areas,
   mixing 10% toward `1/Vₚ` only when `Vₚ>1`. `fork_core.slang:175,378`
   targets the trace and advances `J *= 1+tr(D)` with a floor. A point
   of low support does not by itself generate a force pulling a neighbour
   back. Two identical rows at the same point gather identical values;
   symmetry gives no separating direction. Fast subgrid relative motion
   is averaged at shared nodes. Finite iterations, first-order volume
   update (missing the 2D determinant term), transfer, small nodal mass
   cutoff, fixed-point rounding and contact can leave residual errors.
   Neither exact volume nor lower/upper separation is enforced. Damping
   alone is not a proof of volume loss. This is consistent with
   [Lewin 2024, §2.1](https://doi.org/10.1145/3641233.3664323).

The distinction is observable: O starts with 768 cells of four samples;
at 180 one cell holds ten, 214 hold >4, 165 hold one, and 1,293 rows
have a neighbour within 0.25 cell (half nominal pitch). At 3480 the
maximum is 11 and 1,387 rows are that close. Mean J is 0.99906 and
0.99890 respectively; total reference area stays 768. L/C at 180 have
733 close rows but **worse** character. Local crowding and holes coexist
with near-unit mean J. These snapshots do not prove secular bulk volume
loss. Quantization, ping-pong layout and pass count are not the decisive
packing difference, though traversal order and rounding matter to replay.

## Mandatory offline gate

[character.py](character.py) · [63 per-tick records and hashes](frames.csv) ·
[capture protocol](../study/README.md) · [scene witnesses](../study/scene.png).
The previous area gate cannot compensate for a failed character check.
Run on the same `TAGtick/` layout, camera, seed, map and cadence with
Python, NumPy and SciPy. From `/home/bek/Projects/ppr`:

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
s="$HOME/.cache/ppr-study"
export PYTHONPATH="$s/py${PYTHONPATH:+:$PYTHONPATH}"
python3 -B "$e/character/character.py" "$s" --replay --csv "$e/character/frames.csv"
python3 -B "$e/character/character.py" "$s" --candidate O --csv /tmp/opencode/char-check-O.csv
# Replace O with a staged candidate prefix. L and C must each exit 1.
```

`--replay` verifies archived row/snapshot/conic/history/camera hashes
against the Study A manifests and expects the negative controls to fail.
`--candidate` checks exact tick, seed, publication, camera/revision and P1
phase 3, stable IDs 3073–6144, quarter mass/area, finite enabled water and
the following limits. Incomparable input is an error. Use the same terrain
source hash as Study A; revision 1 alone cannot authenticate a different map.
No image extraction, GPU work or new readback; about 0.52 s per 21-state
CLI invocation here with three concurrent runs. This is an offline
acceptance gate, not an automatic CTest. The thresholds are engineering
guard bands calibrated to these user-labelled controls, not universal
fluid constants. Keep live visual review; no independent validation bed yet.

| Observable | O | L | C | Required |
|---|---:|---:|---:|---:|
| 30 incoming RMS m/s | 4.624 | 4.624 | 4.624 | 4.5–4.75 |
| 60 outward m/s | 3.409 | 1.483 | 1.483 | 2.7–4.1 |
| 89–91 lingering /128 | 16 | 40 | 40 | ≤24 |
| 89–91 cleared /128 | 92 | 56 | 56 | ≥80 |
| 178–182 slow at third tier | 9 | 60 | 60 | ≤20 |
| Rising faster than 2 m/s | 27.51% | 1.56% | 1.56% | 20–35% |
| Impact RMS m/s | 9.256 | 4.631 | 4.631 | 7.4–11.1 |
| Central 95% span, cells | 90.64 | 59.67 | 59.67 | 80–96 |
| Falling strings | 0 | 4 | 4 | ≤1 |

Subtract grid padding 3 and use bar-centred x and basin-local y; `v=160d`
in m/s. Track the 128 initial rows over the first bar (|x|<4, 62≤y<66).
Outward is mean signed-away horizontal velocity, not mean absolute speed.
Linger counts the **same IDs** within one cell of the 8×2 top bar at
all three ticks; cleared is median count below y=48. Slow means the same
IDs within one cell of either 6×2 bar at +28 and speed <2 m/s at **all
five** impact ticks. Other impact scores use five-frame medians. These are
residence and upward-flow proxies, not a measured single-collision
coefficient or interpolated continuous dwell time.

Strings are connected falling runs (`vy<−1`, link ≤0.75 cell) in the
free-flight window y=[12,27), >1 cell clear of lower bars and side walls.
Add one nominal pitch to the centre spans. Require height ≥10, height
≥2× horizontal span and equivalent material width `0.25 N/height ≤3`.
This detects free segments, not necessarily jets disconnected at both
ends. All five impact frames give O=0, L=C=4. At 180 the longest L/C
segment measures 15.45×2.38 cells. This is a different observable from
an isolated thin-neighbour count. Valid upstream flow is checked so
slowing the entire fall or injecting indiscriminate energy cannot win.

## Decision and ranked mechanisms

**Keep the exclusion unless the user changes it.** Fixed particles can
keep O's character (O already does), reduce crowding and approximate a
regular distribution. They cannot guarantee two representatives in every
cell with enough incoming mass under arbitrary merging/diverging flow
while keeping each parcel's mass, trajectory and identity. One heavy
arrival cannot become two without splitting or equivalent mass exchange.
Conversely no re-clustering rule shown fills a genuinely empty cell.
Excluding re-sampling rules out that specific representation, **not**
natural water or all useful spacing corrections. Prior failures are not
an impossibility proof. If exact occupancy is required, explicitly reopen
population, identity and transfer contracts before implementation.

Ranked for **preserving O under current scope**, not similarity to WGSL.
Costs are projections per substep, not benchmarks. `N` rows, `E` candidate
neighbour pairs; dense buckets can make E quadratic. All neighbour methods
need frozen inputs, reproducible traversal/reductions and overflow checks.

1. **Unilateral minimum spacing.** [Macklin et al. 2014, particle
   contacts](https://matthias-research.github.io/pages/publications/flex.pdf).
   O(N+E) per Jacobi sweep, low storage relative to pressure solves.
   Degree bounds and stable pair ties prevent order-dependent blowups;
   finite sweeps leave residual overlap, may jam bars or alter angular
   momentum. Moderate contact risk. This is inequality contact, not
   [Akinci et al. 2013](https://doi.org/10.1145/2508363.2508395)
   cohesion. The [rejected signed pair law](../cohesion/README.md)
   attracted near its cutoff, repelled at short range and grew strands.
   Do not reuse that law; its result also cautions against assuming
   repulsion alone will fix openings.
2. **Particle density projection.** [Macklin & Müller 2013](https://mmacklin.com/pbf_sig_preprint.pdf)
   with the [2014 unilateral variant, §7](https://matthias-research.github.io/pages/publications/flex.pdf).
   Project only positive density excess after the grid prediction, not
   under-density at a free surface. At least multiplier and correction
   traversals per iteration, O(N) state, ordered sums and barriers.
   Regularization and relaxation needed; pressure duplication and boundary
   deficiency risk. No negative-pressure pull, artificial cohesion or
   vorticity boost. Better for clusters than exact coincident twins.
3. **Local SPH residual pressure.** [Raveendran et al. 2011, Hybrid SPH](https://pub.ista.ac.at/group_wojtan/projects/2011_Raveendran_HSPH/HybridSPH_Preprint.pdf)
   motivates global grid plus local correction, not this exact PB-MPM
   coupling. Density then symmetric pressure over E, deterministic paired
   impulses, no extra viscosity. Explicit acoustic CFL must fit 1/480 s;
   double pressure, noise, calibration and energy risks exceed projection.
4. **MLS/APIC with separate particle incompressibility.** [Jiang et al.
   2015](https://doi.org/10.1145/2766996), [Hu et al. 2018](https://doi.org/10.1145/3197517.3201293).
   PPR already carries affine motion. A transfer change alone supplies no
   nearest-neighbour inequality. A real local density term still costs
   neighbour passes or another pressure solve. Fixed nine-node stencil
   is reproducible; new moments, conditioning and altered transfer threaten
   fork parity and every material. High scope, weak attribution.
5. **Conservative re-clustering (currently excluded; first for literal
   slot semantics).** [Continuum Foam, 2015](https://www.cs.columbia.edu/~cxz/publications/foam_2015.pdf)
   addresses sampling holes; [Chen et al. 2021](https://arxiv.org/abs/2101.12408)
   address APIC resampling momentum. Neither is a drop-in two-slot rule.
   Requires stable binning, sorted reductions, deterministic allocation,
   capacity/overflow and lineage, mass, reference volume, temperature,
   linear and affine angular momentum accounting, energy audit and
   publication/history remap. Highest contract risk. Variable masses
   conflict with fixed quarter-area rows and this ID-based gate; require
   explicit policy and mass-weighted cohort tracking before a trial.

The [surface-energy experiment](../energy/README.md) failed calibration;
the [radius trial](../study/README.md) bridged air. Neither is a spacing
constraint. No previous experimental mechanism is being reinstated.

## Withdrawn half-pitch experiment — historical only

If keeping fixed population, compare **A=O** against **B=O + one
compression-only spacing projection**. No L/C, added pressure, attraction,
renderer change or retuning. Same K5/8, all 21 ticks, modes and frozen
readbacks per Study A. Water and magma independently, exactly 0.25 area,
same substance and equal mass only. Apply at final transport once per
substep, not once per K iteration. Build complete symmetric neighbour
sets from frozen pre-transport positions. Reject overflow, do not truncate.
For distance `d<0.25` cell give each endpoint opposite outward offsets
`min(0.25*(0.25−d),0.0025)/max(degree_i,degree_j)` along the line of
centres. Use stable ID tie direction for coincidence, paired integer
rounding toward zero, checked sums, existing swept terrain transport.
Sum of magnitudes ≤0.0025 cell per row. This is a partial geometric
de-overlap, not a hard guarantee. Keep carry unchanged; equal offsets
preserve free-pair centroid, **not necessarily angular momentum**.
Account for relocation torque and contact reactions; reject uncompensated
drift above the matched O free-flight test's measured numerical envelope.

* First pass every character limit and user review. No trade against holes.
* Require ≥20% fewer water rows below 0.25 nearest spacing at both 180
  and 3480 (≤1034 and ≤1109), no increase in magma close counts at those
  ticks, and ≥20% reduction in O's 711-site water pocket at 180 (≤568
  sites in the corresponding registered impact region; check for shifted,
  merged or exterior-connected gaps). No more than O's five P1 large-thin
  water observations or zero magma ones. These are experiment screens,
  not a waiver of any standing acceptance target.
* Verify protected open (184,78) 3×3 wake, zero physical and rendered hits
  across modes, audit historical (184,72) against O's nonzero terrain
  baseline. Preserve separated streams, trapped bubbles and wall/bar gaps
  on matched control inputs; check connectivity and clearance on B's own
  trajectory, not fixed C coordinates when fluid moved. No new bridges.
* Require repeated identical solver snapshots; unchanged unit-area fork
  and solid controls, no lost IDs/mass, no unsupported changes to
  calibration. Run `matter_fork_gpu`, `element_calibration_gpu`,
  `matter_material_gpu` including pool/no-hole, `matter_adapter`,
  `matter_contact_gpu`, `matter_schedule_gpu`, `matter_constitutive_gpu`,
  `particle_pachinko_gpu`, and full 3,700-tick `matter_pressure_gpu`.
  Measure GPU and storage cost. Fail on any gate; do not relax old tests
  if O itself misses one. No trial or solver gates run in this analysis.

This proposal is withdrawn. See the [pitch-scale assessment](../lattice/README.md).
