# Fix attempts against the live repro (tick 180, exact)

Baseline: water 50 components / 135 detached probe cells / 56.5 cells^2 void /
7.25 largest / bbox y 34..160.6. Magma 1 / 0 / 9.0 / 0.75 / bbox y 34..53.9.

| variant | water comps | detached | void | largest | bbox y | contract |
|---|---:|---:|---:|---:|---|---|
| baseline (0.01/1.0) | 50 | 135 | 56.5 | 7.25 | 160.6 | pass |
| relax 0.5, visc 0.01 | 47 | 124 | 49.0 | 4.5 | 49.7 | **fail** (compression distinctness) |
| visc 0.1, relax 0.5 | 4 | 36 | 29.75 | 2.5 | 51.2 | fail |
| visc 0.2, relax 0.5 | 3 | 25 | 25.75 | 1.5 | 49.3 | fail |
| visc 0.3, relax 0.5 | 3 | 27 | 19.25 | 1.75 | 49.7 | fail |
| visc 0.5, relax 0.5 | 4 | 1435 | 13.0 | 1.25 | 49.7 | fails (tearing) |
| pressure clamp +/-0.05 | 51 | 139 | 58.0 | 7.25 | — | fail (no help) |
| magma visc clamp 1.0 | magma tears: 4 comps, 1400 detached | | | | | fail |
| optical conic cap 128 | field identical | | | | | contract pass; 3 s frame visually identical |

The water calibration wins are strong (54-66% void reduction, 80% detached
reduction, the suspended crest bbox collapses from y=160 to y=50), but every
water viscosity/relaxation change moves the water compression response into
magma's, and `shipped_liquids_have_distinct_loaded_gpu_responses` fails at its
`1e-4` compression floor. Magma viscosity clamping inside [0,1] tears the field;
the baseline `2.0` sign-reversal is numerically wrong but empirically the most
stable of the tested values. The optical conic cap is geometrically correct but
does not change the 3 s live frame, where the bias never reaches the cap or the
visible hole is the splitter/wake geometry.

Decision needed: either accept the water/magma compression-distinctness contract
change and ship water `0.2/0.5` (54% void, 81% detached), or authorize the larger
surface-tension / pairwise-attraction mechanism that targets the field without
changing the bulk compression response.

## Frozen-list pairwise attraction (ported infrastructure)

| policy | water comps/det/void/largest/NN mean/NN max | magma comps/det/void/largest |
|---|---|---|
| 1.25-2.0 pitch, gain 0.1, max 0.025 | 199 / 1173 / 0.75 / 0.5 / 0.025 / 1.421 | 151 / 1034 / 8.25 / 5.0 |
| 0.9-1.5 pitch, gain 0.01, max 0.001 | 51 / 165 / 61.25 / 5.5 / 0.280 / 2.001 | 1 / 0 / 54.5 / 7.75 |

Both are worse than the 56.5 / 9.0 baseline: the attraction collapses the lattice
at high gain and destabilizes/expands the magma at low gain. The frozen-list
infrastructure compiles and runs, but the policy needs a different gate/sign or
a different mechanism; do not ship either tuning.

## Final candidate: bounded liquid PIC displacement

`solver.slang`: for liquids, cap `|d|` (the PIC part of the per-substep
displacement) at `0.05` cell/substep before integration. The affine term and
the volume projection are untouched.

| tick 180 | baseline | PIC clamp |
|---|---:|---:|
| water components | 50 | **1** |
| water detached cells | 135 | **0** |
| water void | 56.5 | **30.5** (-46%) |
| water largest void | 7.25 | **2.5** |
| water bbox y | 34..160.6 | **34..50.1** |
| water NN max | 1.984 | **0.690** |
| magma components/detached/void | 1 / 0 / 9.0 | 1 / 0 / 8.75 |
| magma NN max | 0.525 | 0.534 |

Contract: `game.tests.element_calibration_gpu`, `matter_material_gpu`,
`matter_adapter`, `world_lighting_material` all pass with the clamp (419 s
total). The clamp is the first candidate that reduces the suspended crest and
detachment without changing the material calibration.

## PIC clamp threshold sweep (exact tick 180)

| cap (cell/substep) | water comps | detached | void | largest | bbox y | magma void |
|---|---:|---:|---:|---:|---|---:|
| 0.025 | 4 | 30 | 23.75 | 1.5 | 34..49.9 | 7.0 |
| 0.050 | 1 | 0 | 30.5 | 2.5 | 34..50.1 | 8.75 |
| 0.100 | 12 | 66 | 57.75 | 7.0 | 34..76.1 | 9.0 |

The useful interval is 0.025-0.05; 0.1 already lets the ribbon escape. 0.05 is
the best joint (zero detached, no suspended bbox); 0.025 trades 30 detached for
a smaller void. The limiter is dissipative and is not momentum-conservative;
that policy question remains at Checkpoint 2.

## 3x pachinko bed (all five pools, open top, lamp above)

Every basin's block is seeded 48 cells above the pool (3x the original 16) and
falls onto a centred 8x2 first stair, then two staggered 6x2 second stairs.
The shell top stays open; a free-standing `lab_emitter` lamp sits above each
pool. `pachinko-maps.png` is the requested flat top-down map per pool
(filled=material, red=enclosed void, gray=stairs).

Exact tick 180, baseline (no limiter) vs relative-motion 0.005:

| pool | baseline comps/det/void/largest | relative 0.005 |
|---|---|---|
| sand | 171/2800/99.0/2.25 | 171/2800/99.0/2.25 |
| water | 24/456/33.0/3.75 | 5/148/59.25/8.5 |
| magma | 2/1439/21.5/1.0 | 2/1437/20.25/1.0 |
| clay | 1/0/107.75/88.75 | 1/0/107.75/88.75 |
| snow | 1/0/7.5/0.5 | 1/0/7.5/0.5 |

The relative limiter reduces water detachment but increases its void on this
harsher bed; magma is effectively unchanged. It also **fails**
`engine.tests.app.matter_fork_gpu` (frozen production oracle) and
`game.tests.element_calibration_gpu` (liquid response contract). It is not a
shippable candidate as-is.

## Unified pachinko Lighting Lab (user-requested map)

`lighting_lab` and `lighting_lab_repro` now generate the same map: every pool
has four splitter stories (centred 8x2 at y+46 and y+34, staggered 6x2 pairs at
y+22 and y+10), the block drops 60 cells above them, and the overhead lamp is
16x2 instead of 4x2. `populateLightingLab` applies this to all five pools; the
worldgen test expects the new `94u + row` seeding and passes in clang-rel.

The map change is independent of the accepted simulation candidate; the live
release game runs it for visual assessment. Astra's next scope is the particle
rendering path (MSAA/filtering/conic/support) plus the state-of-the-art survey,
not more map or simulation work.
