# Particle transport, pacing and GPU review

Scope: Lighting Lab, the production PB-MPM fork and its GPU adapters. The
original review below describes O before contact integration. Line numbers
in that review refer to the pre-integration tree.

## Opt-in contact integration

`--game.experimental_contact true` selects the extra program at startup.
Omitted or `false` uses O. No environment flag is needed. The Physics tab
sets one free-travel budget in cells/substep (0.00625–0.25, equivalent to
1–40 m/s). The two paths deliberately differ in force timing:

- O retains the original transport, brush and carry checks against that
  budget. Changing the gravity application point would break snapshot parity.
- Contact gathers, reduces equal-and-opposite pair impulses, consumes and
  verifies. The consume stage limits the combined gather, pair impulse,
  gravity and radial displacement once. Both the swept endpoint and PIC
  carry start from this limited leg. Body/terrain constraints and geometric
  repairs follow without another clamp. The spring is a force, not a
  geometric projection. The experiment therefore changes both pair forces
  and integration timing; it is not an isolated comparison of the spring.

`contact.slang` compiles the split specialization of `solver.slang` only
when selected. The extra three synchronized dispatches per substep change
K5 from 136 to 160 per tick. Contact scratch is 128 + 40N bytes (491,648
at 12,288 rows), plus 128 status bytes per tick and 24 extra dispatch
roots. The original programs do not bind contact storage.

The certificate uses actual rounded endpoint and terrain path extrema,
not the unlimited impulse. In exact arithmetic two free legs have relative
length ≤ 0.25 + 0.25 = 0.5. This alone does not guarantee admission:
field 18 rejects off-axis equality and measures a conservative component
envelope, including recovery. Its search margin is 1 − 0.5 = 0.5 cell;
the verification extent remains 0.5 + 2 × 0.5 = 1.5 cells. Field 17 also
tests the swept chord for crossing. Endpoint overruns are counted and
logged, never used to clip a resolved position.

### Current centered board, Linux/Vulkan RTX 2080

Two repeats per resolution (1920×1080 and 3840×2160), 3,480 requested
ticks each. Each row reproduced across repeats and resolutions. Maxima
are cells/substep; endpoint distance includes FP32 position rounding.

| Gravity / forcing | Rate | Raw free | Limited | Max endpoint (tick) | Outcome |
|---|---:|---:|---:|---:|---|
| 1× | 120, 180 | 0.282983 | ≤0.25 | 0.25000662 (133) | complete |
| 2× | 180 | 0.317632 | ≤0.25 | 0.25000750 (89) | field 17, tick 97 |
| 3× | 180 | 0.398635 | ≤0.25 | 0.25000754 (75) | field 17, tick 933 |
| 1× sustained push | 60, 240 | 0.406451 | ≤0.25 | 0.25004090 (578) | complete |

Same push as below. The raw maximum exceeded the limit on 368 push ticks
and four normal ticks. Field 18 never fired. Both rejected chords had
positive endpoint order dots, so the grazing test decided them. At tick
97, rows 5363/5366 reached 0.49993205 (deficit 0.00006795); at tick 933,
5815/6004 reached 0.49995595 (deficit 0.00004405). Both exceeded the
0.000016205237 allowance. These transactions failed, without retry or
publication. Replays without measurement atomics confirmed both failures.

Complete snapshots retained 12,288 unique identities and 550,400 kg.
SHA-256:

- Contact normal: `cebeb917a636d21ec0934256e3683681ebd1d88388775a5152f9afdadbaed4d7`
- Contact push: `06e4b8246623092b3f0fcefc96e1fdfcc5e85ac01a1fb72e33ad604746d396d3`
- O normal, omitted, false and pre-port shader replay:
  `c06415790b9e721a4a108a25f50e8aafbb759f2143d13c0ac78f29c6dbc55e5e`.
  The historical normal hash below predates centering the board (first
  sand x changed from 43.25 to 59.25). O push still matches the earlier
  centered-board push hash below.

## Original O review

## Findings, by severity

1. **High — unbounded commanded transport and carried velocity (fixed).**
   `assets/shaders/pbmpm/solver.slang:619–671` reconstructs a translation
   and a separate affine moment. Gravity and the brush enter *after* that
   gather, and body penetration can change carry again
   (`fork_core.slang:510–554`, `solver.slang:268–280`). Limiting only the
   gathered value misses those sources. The final integration now bounds
   the velocity used for transport, the radial kick separately, and the
   resulting velocity after terrain response. Finite checks still reject
   invalid rows. The cap does not scale D, F, pressure or density relaxation.
2. **High — elapsed time could be lost or charged at the wrong rate (fixed).**
   `ColonyDriver` admits at most ten ticks of scaled time across held slices,
   deferred time and credit earned before a speed change. Each advance releases
   at most five slices. Excess wall time slows the simulation instead of growing
   catch-up debt. Previously admitted ticks and fractions survive rate changes.
   `serviceSimulation` can resume a held slice on the same turn after a GPU
   release, subject to presentation and input handling. The next fresh deadline
   accounts for fractional credit and the selected speed.
3. **Medium — misleading rate display (fixed).** The top bar emits `set_speed`
   (`game/ui/ColonyPanel.cpp:929–936`). Buttons and keyboard share the
   same dispatch, world-generation check, and `applyIntent_`
   (`game/Game.Application.cpp:2958–2972,3132–3146,7794–7796,9710–9717`).
   The former lab selection ran on world framing, not on each frame
   (`:1503–1516,2021`). The only other reset is shutdown/new driver.
   No speed preference is serialized; checkpoint `m_tick_hz` describes
   physical time. Dividing ticks by simulated seconds always reported
   the fixed rate. The performance panel counts completed resident particle
   ticks per wall second separately from the request, reports held and
   deferred ticks, and flags slowdown when the admission limit refuses time.
4. **Medium — bounded translation does not bound stress or deep recovery
   (proposal).** `solver.slang:398–414,679–704` scatters
   `w*m*(d + D*offset)`. Even for small d, D and the local population
   can exhaust a node's range. `fork_core.slang:118–140` rejects integer
   conversion overflow for scatter; the separate non-accumulating node
   conversion saturates finite extremes. At scale 10⁷ the absolute budget
   is 214.7483647 per word. Shared and global unsigned reservations
   (`solver.slang:197–227`, `sparse_address.slang:66–80`) bound every
   signed prefix, including cancelling terms. Integer sums are order
   independent on accepted ticks; the first diagnostic claimant need
   not be deterministic on rejection. Retain these guards. Consider
   opt-in maximum absolute-budget counters before changing precision.
   Initial penetration repair and outward representable-point nudges
   (`terrain_motion.slang:395–499`) are geometry corrections, not velocity.
   Do not truncate a repaired point back into a solid. A bound on the
   distance between stored coordinates would require a separate policy
   for edits that embed particles.
5. **Medium — dispatch and memory costs (proposal).** At K=5, eight
   substeps issue `8*(7+2*5) = 136` compute dispatches: 56 discovery,
   40 destination initialization and 40 fused transfers
   (`lib/engine/matter/Matter.Gpu.cpp:1832–1847,1939–1994`,
   `Matter.Gpu.Sparse.cppm:kDiscoveryDispatchCount`). Discovery is shared
   across K, possible because positions move only on the last gather.
   The final scatter uses the old stencil, and the next substep reads
   that grid. Do not elide the scatter or destination initialization
   without proving generation ownership. Profile CPU root creation and
   destination clearing first. Reuse requires completed-fence ownership.
   With 12,288 rows, copying the working 72+28 byte split is 1,228,800
   bytes/tick before transfer traffic; two sets cost 2,457,600 bytes at
   exact capacity. Normal status readback is 24 bytes. On a 1031² grid
   the two sparse payloads and budget alone reserve up to
   `3*129²*64*4*4 = 51,121,152` bytes (`Matter.Gpu.Sparse.cpp:40–70`).
   Measure active pages and cold-row writes before redesigning copies.
6. **Medium — divergence and synchronization (proposal).** The six-cell
   bucket with one-node halo uses an 8×8 tile. `solver.slang:554–618,706–731`
   synchronizes tile initialization, contact/candidate preparation and
   shared scatter before merging. Rejected lanes must still reach group
   barriers. Shared arrays for four 256-word tiles plus 64 sand float2s
   consume 4,608 bytes per group, before compiler overhead. Underfilled
   groups, divergent constitutive SVD paths, CAS retries and long terrain
   traversals can reduce utilization. Measure group fill and retry
   distribution before splitting materials or removing barriers.
7. **Low — tuning overhead (proposal).** No new dispatch or per-particle
   array. A 32-byte tick constant is bound on all 40 fused stages for
   viscosity instead of 16 bytes on eight final stages (1,152 additional
   logical bytes per tick, excluding backend alignment). The two velocity
   tests use squared lengths and normalize only on saturation. The
   render controls reuse bytes 36 and 40 of the 48-byte grid tuning
   block. Culling conservatively admits the largest selectable non-gas
   footprint (`assets/shaders/grid_particle_prepare.slang:605–608`),
   so cached lists remain valid but may draw extra edge candidates.
   Consider including radius in the cull key only if this is measurable.

## Bound and operating modes

The quadratic kernel (`assets/shaders/pbmpm/types.slang:295–305`) uses
`floor(p)-1 .. floor(p)+1`. Its nonnegative one-dimensional weights
sum to one; the node centres are offset by 0.5. The second moment is
1/4, hence the factor four on the affine gather. A translation of at
most one cell per substep shifts each stencil by at most one node.
That is a geometric overlap condition, not an acoustic CFL theorem.
For the production liquid pitch √0.25 = 0.5 cell, require two opposed
translations to cover at most one pitch. The equal per-row share is
`min(1, 0.5/2) = 0.25` cell. This is a conservative policy; no positive
speed alone guarantees ordering for arbitrarily close particles. There
is no production spring-frequency or neighbor-search term to include.

`d = v*dt`, so the ceiling is 120 cells/s or 40 m/s. The brush may use
at most half the selected velocity budget, reserving the other half
for background motion before the combined cap. This allocation is a
policy, not a stability constant. The largest legal tool contributes
at most `1000*3/480² = 0.01302083` cell before falloff. At default
gravity the contribution is `29.4/480² = 0.00012760` cell. Neither
depends on the menu. The selector and keys 1–3 request 30/60/90 ticks
per wall second. The default 2× is real time. Every tick still advances
eight 1/480-second substeps. The measurements below used the former
60/120/180/240 targets.

### Forced-motion evidence

Linux/Vulkan, RTX 2080. Each row below represents four 3,480-tick runs:
two at 1920×1080 and two at 3840×2160. Temporary diagnostic atomics
recorded maxima across substeps before integration and after response.
These are different points in the force sequence, not a per-particle
before/after pair. The last column counts ticks with a final gather above
40 m/s, not individual clamps.

| Gravity | Requested ticks/s | Push | Gather peak m/s | Carry peak m/s | Ticks over |
|---|---:|---|---:|---:|---:|
| 1× | 180 | off | 38.31058 | 38.30999 | 0 |
| 2× | 180 | off | 44.25689 | 39.999996 | 34 |
| 3× | 180 | off | 52.13196 | 40.00000 | 45 |
| 1× | 60 | sustained | 63.67897 | 40.00000 | 236 |
| 1× | 240 | sustained | 63.67897 | 40.00000 | 236 |

Push: 1,000 m/s², 32 m radius, centre (184.5/3, 110.5/3) m.
All 69,600 tick verdicts were clean. Peak sequences and final snapshot
bytes matched within each row and across the two push rates. All final
states were finite and retained all 12,288 identities, material, volume
and mass (550,400 kg). Baseline carry headroom was 1.69001 m/s (4.23%
of the cap). Baseline SHA-256 matched unmodified O:
`1dc44859d2b627d4d58a96250f70ace1f1d26eaa806170833571746fc77428ca`.
Both push rates produced
`e231fb7b8bea2cf7b99a566a47dc764529661084b41d5ccf50884af5bbdb0234`.
These runs selected driver modes programmatically, not by clicking the
menu. They measure numerical behavior, not sustained real-time throughput.
The cap applies to commanded motion; subtracting two rounded FP32 world
positions can also include endpoint rounding.

## Can smaller simulation particles stitch the pool?

**No, not by changing a radius in O.** The grid sees carried volume,
not a collision disk. For visual continuity try **1.0× draw radius,
0.10 threshold** on the Physics tab. The defaults remain unchanged.

### Units and packing

`game/colony/MatterRuntime.cpp:331–338` converts inventory to grid units:
`V = volume_m3 / (h² thickness)`. The lab has 1 m thickness, `h = 1/3 m`,
1024 cells of world width and a padded solver edge of 1024 + 7 = 1031.
The 3×3 quadratic stencil spans three node centres per axis, with basis
support extending 1.5 cells (0.5 m) each way. It is independent of V.
All 12,288 captured rows have V = 0.25 cell². One row represents
1/36 m², or 1/36 m³ here. Its material mass is density times that volume.

| Length | Cells | Metres |
|---|---:|---:|
| Square seed pitch s | 0.500000 | 0.166667 |
| Equal-area physical radius r | 0.282095 | 0.094032 |
| Equal-area triangular-lattice pitch | 0.537285 | 0.179095 |
| Experimental pair cutoff, equal rows only | 0.500000 | 0.166667 |
| Neutral liquid support R, 1× / 1.6× / 2× | 0.430462 / 0.688739 / 0.860924 | 0.143487 / 0.229580 / 0.286975 |
| Isolated contour, same scales, θ = 5/28 | 0.379267 / 0.606827 / 0.758533 | 0.126422 / 0.202276 / 0.252844 |

`App.Renderer.GridPass.Particles.cpp:327–330` derives the presentation
radius from the inventory. `πr² = V = s²` for square packing; for
triangular centres with hexagonal Voronoi cells, the primitive vectors
meet at 60°, so `πr² = V = s² sin(60°)`. This is equal area, not tangent
disks. O seeds square and the prior settled measurement had a square
signature near s = 0.5, g(0.5) ≈ 8.7. A radial peak alone does not establish
angular order; neither lattice is enforced. Only the opt-in experiment
used `rc = (√Vi + √Vj)/2` (0.25 cell per participant, 0.5 centre distance;
1-cell search). Reducing this repulsive range would not attract centres.

### What compression actually does

`pbmpm/solver.slang:626–657,676–701` scatters `Qj = Σi wij Vi` and
gathers `Gi = Σj wij Qj` (subject to fixed-point truncation). For G > 1
the liquid state moves 10% toward 1/G; G ≤ 1 gives no such correction.
`fork_core.slang:187–198,393–394` feeds the reciprocal into the affine
trace correction and updates the state with deformation. Thus `N V`
is conserved reference area, **not** a hard constraint on occupied area.
Compressing a uniform square population to pitch 0.4 at unchanged V gives
mean Q = 0.25/0.4² = 1.5625; at that G, a state of 1 moves to 0.964,
favoring expansion. Local clustering can survive grid averaging. Neither
oscillation nor a stable compressed equilibrium follows from a cutoff.
O has no minimum-distance guard: finite overpacking alone reports success.
Extreme loads can instead trip scatter range, invalid state or terrain
guards. Changing only presentation r shrinks the contour, leaving Q
unchanged. Halving r **consistently** at fixed count quarters reference
area and mass at fixed density; holding mass instead quadruples density.

### Resolution and the limit of the volume measurement

At fixed h, halving s and r with V = 1/16 needs four times the rows
(16/cell) to preserve total mass and area. At fixed four rows/cell,
halving h instead needs four times the rows **and** roughly four times
the grid nodes for the same world (2055² padded); V stays 0.25 in new
cell units. In either case R/s is unchanged when R follows r. Only
holding R fixed in metres while halving pitch doubles R/s. Finer h
also halves the physical speed budget at unchanged dt and cell limit.
Neither refinement was applied to the live solver.

There is **no K5 particle-count cutoff**. There is one scalar volume
observation per node. In a periodic uniform interior the scatter matrix
W has at most one independent scalar per cell on average; `WᵀW` cannot
recover its null space. Repeating the transfer five times at fixed
positions adds no spatial samples. For particles sharing one stencil,
the local bound is nine independent weights, not nine resolved particles
per cell throughout the world. Numerical rank check: sample each axis
at `(i+0.5)/n` using weights `[0.5(1-f)², 0.75-(f-0.5)², 0.5f²]`,
then tensor the axes. For n = 2,3,4 local ranks were 4,9,9. Wrapping a
12² grid gave rank 144 for both 576 and 2,304 columns; both uniform
populations deposited exactly 1 per node before quantization. These
are volume observations, not limits on advected identities, momentum
or quadrature quality. Extra rows can improve sampling without adding
independently resolved pressure modes.

At 49,152 rows two exact-capacity 100-byte solver sets grow from
2,457,600 to 9,830,400 bytes. Particle/stencil visits grow 4× at fixed
K and substeps; this is not a prediction of 4× GPU time.

### Contours and coverage

There is no `kParticleDrawRadiusScale` symbol in this tree. The draw
multiplier a is `m_particle_radius` (`grid_tiles.slang:673–690`).
For a neutral liquid `R = 1.5259485586 a r`. In
`grid_particle_density.slang:82–88,161–166` the kernel is
`A t²(3−2t)`, `A = (10/7)/1.5259485586² = 0.613510745`,
`t = clamp(3(1−distance/R),0,1)`. Solving at θ = 5/28 gives an
isolated contour C = 0.881069 R; θ = 0.10 gives 0.914683 R.

Two hard contours touch at C/s = 1/2. To cover every point, the
farthest square point is the half-diagonal (C/s ≥ 0.707107); the
triangle centre is two thirds of the altitude (≥ 0.577350). Actual
densities add: at symmetric holes solve the kernel at θ/4 or θ/3,
respectively, giving required R/s of 0.748285 or 0.616965 there.
At 1×, 1.6× and 2× the square-seed R/s is 0.860924, 1.377479,
1.721849; C/s is 0.758533, 1.213653, 1.517067. Even 1× covers the
ideal square. Real gaps depend on local spacing, conic deformation,
filtering and pixel footprint, not just the mean pitch.

### Bounded GPU readback

The existing `runDensityCohort` fixture rendered 3,072 settled flat-pool
O rows at tick 3,480 through the textured liquid path with the Physics
fields set directly. Coordinates in cell units, 96×24 field, 512×128
raster before padding, 1024×256 output. Interior: [6,90) × [4,8),
37,632 pixels. Acceptance: fewer interior pixels below 0.5 alpha,
≤5% growth in integrated alpha area and zero visible pixels in the
protected air strip [6,90) × [13,16). GPU times are medians of 13 warm
frames out of 16, fixture GPU total, not simulation or full-game timing.

| Radius / θ | Interior ≥0.5 | Holes | Area (cell²) | Growth | GPU ms |
|---|---:|---:|---:|---:|---:|
| 1× / 5/28 | 99.777% | 84 | 816.05 | — | 0.426 |
| 1× / 0.10 | 99.920% | 30 | 838.51 | 2.75% | 0.422 |
| 1.6× / 5/28 | 100% | 0 | 888.32 | 8.86% | 0.453 |
| 2× / 5/28 | 100% | 0 | 924.32 | 13.27% | 0.491 |

All four kept the strip at zero alpha. Of 154,208 pixels at least one
cell from every centre, only 2× crossed half alpha (one pixel). This
does not guarantee preservation of arbitrary narrow channels. Threshold
0.10 passed; the two larger radii failed the area budget. The small
timing difference for threshold alone is inside observed variation.
No extra GPU allocations for either slider. A separate regular 96×8
patch at 4 versus 16 rows/cell gave 100% interior coverage for both,
804.64 vs 801.06 cell² and 0.406 vs 0.486 ms. The fixture's hot+cold
buffers alone rose from 307,200 to 1,228,800 bytes. This is a rendering
comparison, not a new settled simulation or a finer-grid benchmark.
