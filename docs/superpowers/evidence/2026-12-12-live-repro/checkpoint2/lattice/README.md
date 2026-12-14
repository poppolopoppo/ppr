# Pitch-scale contact — measured controls, proposed A/B only

**Historical map:** see the [32×4 contact trial](../contact32/README.md)
for the latest authorization, ratios and map revision.

**Withdraw the 0.25-cell cutoff.** It permits half a pitch of penetration
before acting. Storage is independent of collision. The missing operation
is a normal response to the *pair gap* at approximately 0.50 cell. O is
the motion reference, **not** the spacing target. No production edit or
contact run. [Character gate](../character/README.md) still applies.

![Water centres and radial distribution](water.png)

## Geometry and evidence

`docs/prototype.wgpu:6985–88` gives a 0.50 radius, hence 1.00 centre
distance for tangent equal circles, equal to one cell pitch. The 0.55
boundary target is separate: at 7529–35 the SDF test is `<0.50` and
inward normal speed reflects with `custom.restitution`. Two slots in
one cell do **not** imply unit separation. Splitting changes population;
`particlesPullApart` at 7475–92 tests exact equality. Neither enforces
diameter. The direct particle interaction in this source is soft:
Gaussian density (7592–7634), `5 max(ρ/ρ₀−1,0)/max(ρ²,ε)` multiplying
the pressure gradient, approach-only Monaghan term and separate spike
term (7642–92), then XSPH (7789–7850). Kernel scale 1, cubic gradient
support to 2, not a switch at 1. The pressure coefficient cannot pull.
I found no hard `d>=1` pair solve here. Tangency is the geometric
interpretation of the observed prototype lattice, not a proven invariant
of the disabled branch (line 56); no prototype RDF was measured.

In PPR the area per row is V, not the area of a literal disk. A square
control area gives pitch `a²=V`; use radius `R_i=√V_i/2` and pair
threshold `r_c=R_i+R_j`. Thus V=.25 gives R=.25 and **r_c=.50**.
An equal-area triangular lattice instead has `a² sin(60°)=V`, giving
`.537285`; tangent .50 triangular packing would have **15.47% more
rows per area** than reference. Equal disk area would give diameter
`.56419`, impossible without overlap at four rows/cell even in triangular
packing. Use .50, matching the seed, not a forced sixfold rest length.
Unilateral contact can support a loaded network; it cannot attract a
separated neighbour, select a crystal orientation, or guarantee a lattice
in a liquid. A perfect square network can shear. A free surface needs no
specified coordination.

### Why the grid can stop motion too early *and* allow overlap

`types.slang:295–306`, `solver.slang` (`fusedIteration`, gather and
scatter), `fork_core.slang:162–176,369–376`, and the enabled default
in `Matter.Gpu.Types.cppm` give, ignoring fixed-point rounding:

```
Q_i = Σ_nodes w_ni Σ_j w_nj V_j
J_i ← .9 J_i + .1/Q_i             only for Q_i>1
trace(D) ← (1−λ)trace(D) + λ(1/J_i−1)    after viscosity
J_i ← max(.05, J_i(1+trace(D)))          at integration
```

The three node centres span two cells (four pitches). The quadratic
weight reaches 1.5 cells per axis; two rows can share nodes at offsets
approaching three cells per axis, depending on phase. **Two cells is
neither a rest distance nor a repulsion cutoff.** For rows at node
centres the 1D weights are `(1,6,1)/8`. Their autocorrelation at offsets
0,1,2 is `(38,12,1)/64`; at two cells along x the contribution to Q is
still `.25×38/4096=.002319`. In a crowded neighbourhood Q>1 can induce
expansion well before a given pair touches. Shared nodal velocities also
reduce relative motion without contact. When the expansion stops there
is no pair pull to close a residual gap. This is how “repulse and lock
from further away” can occur. There is no static lock test or universal
positive gap.

Counterexample: tile four identical subcell offsets per cell periodically,
even all four coincident. For each offset the translated quadratic weights
sum to one at every interior node. Deposited area is `4×.25=1` and every
Q is one, just as for the square lattice. With J=1 and no relative motion
there is no separating correction. No gain on this scalar can distinguish
those states. No liquid pair-normal test intervenes between nodal contact,
gather and swept terrain transport. A renderer can hide the difference,
not change the centres.

## Measurements

[Per-frame results](metrics.csv) · [full g(r) bins](rdf.csv) ·
[measurement](measure.py) · [flat fixture](pool.py) · [plot](plot.py).
Pachinko uses Study A's frozen live rows. The independent flat pool is
the isolated headless lab fixture, same quarter-area 48×16 seed, floor
and 92-cell clear width, no stairs, seed lowered to the floor; tick 3480
water RMS O=.02287, L=C=.02217 m/s. It is not the live bed with a crop.
The evidence-only `--pool` branch of `../energy/stage.py` changes the
fixture outside the source tree. O uses `fb816633` solver and fork.
All ten sampled live water hashes per tag match the character archive;
L and C water bytes match in both beds at every sampled tick.

Water, all 3,072 centres. `F4/F6` and `ordered` are percentages.
Dash means no resolved first peak, **not** the maximum within a forced band.

| Bed, tick | Tag | peak | g(.50) | ψ4 | ψ6 | F4/F6 % | ordered % | median nearest | nearest <.45 / .45–.55 / >.55 % | pairs <.45 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Seed, 0 | O/L/C | .500 | 12.467 | .959 | .120 | 91.80/0 | 91.80 | .500 | 0/100/0 | 0 |
| Pool, 3480 | O | — | .843 | .560 | .429 | 2.18/.07 | .81 | .348 | 85.91/13.05/1.04 | 2594 |
| Pool, 3480 | L=C | — | .736 | .681 | .477 | 4.17/.03 | 2.54 | .340 | 85.64/13.80/.55 | 2553 |
| Pachinko, 180 | O | — | .746 | .502 | .408 | 1.24/.03 | .13 | .278 | 89.65/7.45/2.90 | 3111 |
| Pachinko, 180 | L=C | — | .758 | .605 | .437 | 4.52/.03 | 2.60 | .352 | 84.28/15.14/.59 | 2615 |
| Pachinko, 3480 | O | — | .678 | .480 | .389 | 1.27/0 | .07 | .274 | 83.63/9.24/7.13 | 2736 |
| Pachinko, 3480 | L=C | — | .816 | .485 | .387 | 1.53/0 | .23 | .296 | 85.94/10.32/3.74 | 2876 |

O has no resolved first shell at **any** tick 178–182. At 180, 1,293
**rows** have a neighbour below .25; that is **988 unordered pairs**.
At 3480 on pachinko, 187 rows are slower than .05 m/s with no neighbour
within .55. Only one of the 219 widely spaced rows has reconstructed
Q>1. In the flat pool 32 are wide and slow, none wide with Q>1, and
2,380 rows are below .45 with Q≤1. These are single-frame observations,
not histories of prior forces. The Q diagnostic redeposits only that
liquid in float64, not a GPU stage readback. The dominant defect is
**disordered spacing on both sides of contact**, not uniformly excessive
nearest distance. Interior-only O pool (1,329 centres) still has median
.348, ψ6=.449, ordered 1.13%, g(.50)=.783. L/C interior first peak
is .300, not contact.

Magma is separately measured, never pooled with water. In O/L/C order:
flat 3480 first peak .275/.275/.275, ψ6 .648/.655/.622, ordered
2.12/2.02/.55%; pachinko 180 peak .400/.400/.400, ψ6 .531/.536/.529,
ordered 5.99/6.45/6.15%. High angular order alone can describe rows
compressed in one direction.

* RDF = directed neighbours per centre divided by `4π(r_hi²−r_lo²)`,
  using reference density 4, not bounding-box density. Bins .025 cell
  centred at multiples of .025, initial half-bin retained. First structural
  peak in [.1,.8] after [1,2,1]/4 smoothing, height ≥1.10, prominence
  ≥.15. Near-zero coincidences reported separately by overlap counts;
  e.g. O impact first half-bin g=6.96. `g50` is raw. All-row g is
  attenuated near edges/air and not an infinite homogeneous RDF. Pool
  bulk uses fixed local [6,90)×[4,8), querying the full bed.
* `ψk=mean_i |Σ_j exp(ikθij)/k|` over k nearest for k=4,6; local,
  not global alignment. Ties and finite-k random order can bias this
  diagnostic. `Fk` counts exactly k neighbours in [.45,.55]. `ordered`
  requires F4 or F6 membership, corresponding local ψ≥.8 and **no**
  closer neighbour below .45. Synthetic square/triangle interiors both
  give 100% ordered, first bins .500/.525, matching dominant ψ=1.

## One contact-only comparison, not implemented

**A=current tree O (both shaders byte-identical to `fb816633`);
B=O plus the following frictionless normal penalty only.**
No added viscosity, attraction, population change, material tuning or
presentation change. Same-material, equal-mass, V=.25 liquid pairs only;
keep unit rows and other phases out. Use cells and seconds. `h=Δt_tick/8
=1/480 s`; K5 is **not** five contact time steps. Solver mass `m=ρV`
is .25 water, .70 magma. For n pointing from j to i:

```
δ = r_c − |x_i−x_j|;  u = (v_i*−v_j*)·n
f = 0 if δ<0 else max(0, kδ−c u)
Δv_i = h f n / m_i;  Δv_j = −h f n / m_j
k/m = 28000 s⁻²;  c/m = 8 s⁻¹;  μ = 0
```

The dashpot is collision restitution only, never tensile or tangential.
`k=7000, c=2` water; `19600,5.6` magma in solver mass units.
No separate bounce impulse. For an isolated pair reduced mass m/2,
`ω=√56000=236.64/s`, damping ratio `c/(2√(km/2))=.0338`.
The unclipped continuous estimate is `e=exp(−πζ/√(1−ζ²))≈.899`.
The discrete law matters: iterate `w' = w−2h max(0,28000δ+8w)`,
`δ'=δ+h w'` until separation, starting `w=1`, `δ∈[0,h]` at 10,001
uniform entry phases. Outgoing speed .878–.930. This is an isolated
normal impact, **not** a stair coefficient. Keep O's slip and swept
normal projection; do not add terrain restitution. Existing grid
dissipation plus inelastic contacts must settle the pool without static
friction or a velocity cutoff. Check rebound with the unchanged gate.

### Stability versus penetration

Kick then drift for a frozen active normal mode with stiffness eigenvalue
`λK` and damping `λC` (mass normalized) has characteristic polynomial
`s²−(2−h²λK−hλC)s+1−hλC`. The explicit stability boundary is
`h²λK+2hλC<4` for positive modes. For equal masses and at most z contacts,
`Σ_edges ((v_i−v_j)·n)² ≤ 2z Σ_i |v_i|²`. A sufficient frozen-network
bound is therefore

```
2z (h² k/m + 2h c/m) < 4
k < 2m/(z h²) − 2c/h
```

For force written as `K_strain δ/r_c`, multiply the k bound by `r_c`;
radius otherwise cancels for a linear spring. At z=12 the limit is
`k/m<30720`, water `k<7680` (`K_strain<3840`), magma `<21504`.
Chosen left side 3.717. Observed O max z at d≤.50 is 11 water, 10
magma across sampled states, **not a bound on B**. Stop above 12; never
drop contacts. This is not a coupled nonlinear MPM stability proof.
Also check relative travel `h|v_i*−v_j*|≤.1r_c=.05` for candidate
encounters (8 m/s); flag swept pass-throughs and missed crossings, never
cap velocity. Reject a violated budget. Normal approach from stored O
overlapping pairs peaks at 3.884 m/s (.0243 cell/step); that does not
bound future tangential speeds or new impacts.

Static load of 16 rows at 29.4 cells/s² on one vertical chain requires
`δ≈16×29.4/28000=.0168` cell, 3.36% pitch if contact carries it all.
5% requires `k/m≥18816`; 1% requires **94080**, outside even the
undamped z=12 sufficient limit 38400. An isolated 3.884 m/s approach
can reach .04865 cell compression by the recurrence above. Keeping
that impact within .025 by undamped energy alone would need
`k/m≥(3×3.884/.025)²/2≈108600`. **Approximate loaded tangency is
testable; exact zero penetration under load is not achievable with this
finite explicit penalty.** If the requirement is hard contact, reject
this penalty rather than shorten its range. No guarantee of crystal order.

### Placement and determinism

1. Leave K5 intact: stage 0 constrained scatter, then four nodal
   projections/gathers with volume feedback and the existing constraint
   for re-scatter. At the final gather freeze old centres, gathered
   translations, affine state and J **before** endpoint integration.
   Contact needs a global dispatch boundary, not a group barrier inside
   `fused1`. Use `v*=d_gather/h`; common gravity cancels in relative
   velocity. No per-iteration spring or fivefold gravity.
2. Reuse spatial ownership, not 64-lane chunk order. `sparse_grid.slang`
   uses six-cell buckets: search all adjacent buckets including diagonals
   and all chunks. Validate swept candidates with expanded bounds, including
   pairs starting outside contact. Reject across-solid links, stale
   generations, duplicate IDs, missing buckets, non-finites and overflow.
   Canonical pair `(minID,maxID)` once; at coincidence choose a signed
   axis from a fixed pair-ID hash with opposite endpoint signs. No random
   ordering, float atomics, truncation or in-place neighbour reads.
   Sort by pair key, compute one equal/opposite impulse, reduce by stable
   endpoint and partner ID with checked fixed-point sums. Barrier before
   consuming. Audit net force, torque and rounding; measure edge storage,
   sort and GPU time (dense search can be quadratic).
3. Add `h Δv` to gathered displacement for **both** current drift and
   carry before `integration`; retain the existing affine/J update, gravity
   once on carry, swept terrain transport and separate carry constraint.
   Do not add geometric terrain recovery to velocity. Preserve final
   scatter bookkeeping and use corrected rows for next substep. Recheck
   post-sweep gaps, including wall compression. No after-sweep teleport.

### Two scales: bulk versus contact

For this A/B **soften nothing**: gain .10, Q threshold 1, λ water 1,
magma .5. A grid edit would confound attribution. The grid owns bulk
volume and shared motion, not a pair rest length. Four gathers at fixed
Q would mix `1−.9⁴=.3439` of the reciprocal into J before integration.
At Q=1.01 from J=1 that is J=.996595, trace target +.00342. A uniform
triangular .50 bed at Q=1.1547 instead drives J≈.954 and trace +.0483,
so the two objectives genuinely conflict there. Square .50 gives Q=1,
no grid correction. Contact-only has **zero** reach at positive gap;
it cannot undo an early stop without subsequent load.

Record Q, J, pre/post-grid normal velocity and contact impulse by gap,
including pairs in (.55,1] that stop approaching before contact. Report
fraction turning outward with Q>1 and residual overcompression. If those
stops persist or calibration fails, reject B. To remove volume feedback
on such a row would require gain **0 instead of .10** on its four
gathers, also removing legitimate bulk recovery there; it would not
remove grid velocity sharing or the J trace law. A scalar row gate cannot
separate one far pair from simultaneous compressed neighbours. No
evidence supports a particular intermediate gain, and no gate change
is part of B.

`Checkpoint.Gpu.Tests.cpp:360–423,2793–2827` uses .25 rows at .50
pitch. Contact can carry the column load instead of compression in J;
removing feedback can also erase recovery after transfer error. Both
can collapse water/magma compression separation or change late height,
speed and inferred density. Each tested difference must beat
`max(1e−4,|water−refined|)` including signed density ordering against
magma and oil; early speed diagnostic only. Pressure is a different
gate: loss of bulk support, sudden release of overlaps or contact kicks
can cause runaway after the tick-3601 dig. Require valid published state
and `max_abs_d<.1`, `max_abs_D<.1` at all observation points through
3700 (`:5187–5269`). These are risks, not observed failures of B.

### Predeclared acceptance (all required)

* Repeat A and B from identical seeds, 21 live ticks, six modes and flat
  fixture. Pass [all character limits](../character/README.md) unchanged
  and live review first. No compensation by coverage.
* Water pool and pachinko 3480 separately: RMS ≤.05 m/s, first peak
  .475–.525, g(.50)≥1.5, ordered ≥25%, nearest in [.45,.55] ≥70%,
  below .45 ≤20%, above .55 no worse than A. Require the same spacing
  tests on the flat bulk. At impact require in ≥4/5 frames 178–182,
  including 180: first peak .45–.55, g(.50)≥1.2, ordered ≥5%, nearest
  in band ≥35%, unordered pairs below .45 ≤60% of matched A (≤1866 at
  180). Both liquids: no worse magma ordered fraction or sub-.45 pair
  count at 180 and 3480 on either bed. These are experiment thresholds,
  not measurements of the prototype.
* Preserve the protected cavity and [Study A air witnesses](../study/README.md):
  zero physical/rendered hits in the open 3×3 wake (184,78) across modes;
  (184,72) has terrain, compare against O. Keep magma streams separate
  at 180, wall and splitter gaps open, and water 300 (199.995,36.893)
  and magma 3480 (279.998,38.426) bubbles on matched witnesses. Track
  corresponding air components on moving trajectories; no new bridges,
  no increased large-thin openings or void area versus A.
* Require repeat byte-identical snapshots per variant, unchanged IDs,
  mass, fork and solids, no stability-budget breach or hidden rejection.
  All eight: `particle_pachinko_gpu`, `element_calibration_gpu`,
  `matter_fork_gpu`, `matter_material_gpu` including no-hole pool,
  `matter_adapter`, `matter_contact_gpu`, `matter_schedule_gpu`,
  `matter_constitutive_gpu`, plus full `matter_pressure_gpu`. No waiver
  if A fails. No solver gates were run for this proposed comparison.

The user reports ten passing clang-rel entries on the reverted tree
(the eight above plus both Lighting Lab checks). Use the revised
`particle_pachinko_gpu` bounds: water holes ≤132, four-phase ≤570,
occupied ≥2795, detached ≤456, peak gap ≤15 probes, bridges ≤2776;
magma holes ≤86, four-phase ≤382, occupied ≥2734. Keep those fixture
bounds separate from the user-reported current-map tick-180 measurements:
water occupied 2942, detached 456, void 33 cells², largest 3.75, bridge
694 cells²; magma occupied 2878, detached 1439, void 21.5, largest 1.0.
For water 178–182 detached spans 381–803 and bridges 681–732.75 cells².

## Distinctions and sources

**Cohesion.** The rejected signed pair law had an attractive branch;
this contact cannot carry tension. Monaghan artificial viscosity in
the WGSL is approach damping, not itself attraction.

**PIC cap.** Limiting velocity modifies travel regardless of pair gap.
The proposed travel check fails the trial; it never edits speed.

**Half-pitch repair.** A .25 cutoff gives no response over [.25,.50),
including 40% compression. The new threshold is .50.

**Surface energy.** Perimeter minimization can contract surfaces and
bridge gaps. Normal contact acts on overlaps even in the interior and
has no surface objective.

* [Macklin et al., Unified Particle Physics for Real-Time Applications,
  2014](https://matthias-research.github.io/pages/publications/flex.pdf):
  minimum-distance unilateral PBD contact; not this explicit spring.
* [Cundall & Strack, A discrete numerical model for granular assemblies,
  1979](https://doi.org/10.1680/geot.1979.29.1.47): granular discrete
  contact, not a water constitutive law.
* [Korzilius et al., Momentum conserving methods that reduce particle
  clustering in SPH, 2014, §4](https://pure.tue.nl/ws/files/3858217/376670351851652.pdf)
  and [Jandaghian et al., Stability and accuracy of the weakly compressible
  SPH with particle regularization techniques](https://arxiv.org/abs/2110.10076):
  pair collisions for SPH disorder, not proof of an MPM lattice.
* [Chen et al., DEM-enriched contact approach for material point method,
  CMAME 404, 115814, 2023](https://jzhao.people.ust.hk/home/PDFs/2023-CMAME-Shiwei.pdf):
  DEM particle–particle and particle–structure contact for multi-material
  MPM, not same-liquid PB-MPM validation. Bounds and thresholds above
  are derived or proposed here, not taken from these papers.

## Reproduction

From `/home/bek/Projects/ppr` on Linux with the existing staged Study A
runtimes, clang-dev test objects, NumPy, SciPy and Pillow. Use a fresh
pool path for acquisition; skip the first Python call for retained data.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/lattice
s="$HOME/.cache/ppr-study"
p="$HOME/.cache/ppr-lattice"
python3 -B "$e/pool.py" "$s" "$p"
PYTHONPATH="$s/py" python3 -B "$e/measure.py" "$s" "$p" "$e"
python3 -B "$e/plot.py" "$s" "$p" "$e"
```

`measure.py` accepts explicit variant prefixes after the output directory.
Use matching pool directories and live `TAGtick` directories. The tables
record input row hashes; raw captures remain external.
