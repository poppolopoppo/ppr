# Final status — water character regression

**Superseded acceptance.** The live comparison rejects both L and C. O
is the reference; [water character](character/README.md) gates further
work. The remaining text records the earlier hole-based decision only.

Base `fb816633`. All work uncommitted.

## Shipped candidate

`assets/shaders/pbmpm/solver.slang`: for quarter-area liquids (`p.volume <= 0.25`),
attenuate the symmetric traceless part of the constrained affine displacement by
up to 50%, smoothstep over principal strain `0.00225–0.0045` per substep. It
preserves translation/trace/skew, adds no buffers or dispatches, and leaves the
unit-area fork transfer unmodified. Plus the `particle_pachinko_gpu` regression
(7.6 s), the Lighting Lab reproducer, and the verification scripts.

## Water crest-bridge holes — improved, accepted as a partial

Exact four-phase pachinko metrics (cells²), off → retained:

| tick | void | gap | detached (180) |
|---:|---:|---:|---:|
| 90 | 12.56 → 4.31 | 42.38 → 8.00 | |
| 180 | 35.63 → 18.25 | 679.25 → 120.25 | 456 → 29 |
| 360 | 118.44 → 59.31 | 410.88 → 14.75 | |
| 660 | 150.00 → 70.44 | 31.63 → 13.06 | |
| 3480 | 141.19 → 78.44 | 14.38 → 5.13 | |

Tradeoff: tick-180 RMS speed 7.00 → 3.50 m/s; the central 95% span shrinks
90.80 → 67.83 cells. About 99% of the KE difference is coherent two-cell motion,
not only numerical shear. Weaker caps recover speed but lose coverage; no tested
setting met both void and detached targets with more energy.

## Magma thread separation — unresolved, documented

- retained limiter: void 23.88→21.00 at 180, 82.75→73.63 at 3480, but thin
  neighbourhoods 34→51 and visible strands remain;
- viscosity-scaled cap: thin 58; magma onset 0.0025: thin 36 but fails the void
  assertion; cap 0.75: thin 49 but largest tick-660 hole 4.75→23.25;
- area-gated `min(viscosity,1)` **with** the limiter: thin **71** at 3480 —
  rejected and reverted;
- production P1 four-sample readback (36 readbacks): isotropic vs native magma
  changes only 6 of 230,400 threshold decisions; strands remain under all three
  presentations. The conic is exonerated.
- Next work must change particle distribution during deformation, not another
  limiter/cap/splat.

## Verification (final tree)

8/8 solver/calibration gates PASS; `matter_fork_gpu`, `element_calibration_gpu`,
`matter_material_gpu` (pool/no-hole), `matter_adapter`, contact, schedule,
constitutive; focused pachinko 7.57 s; pool/no-hole PASS; frozen coverage 2/2
PASS (408 s); full 3,700-tick pressure PASS (916.78 s in the round-2 run);
five-pool replay 50/50 identical. Windows/D3D12 unrun.

## Decision

The water partial is accepted with the measured impact tradeoff. The magma
artifact remains open; Checkpoint 2 is not a zero-blocking sign-off and the
two-artifact goal is not met. Reopen with a distribution mechanism (tensile/
pairwise) and its own gates, not another variant of the current limiter.

## Rendering round (final)

The simulation candidate is accepted. Three bounded rendering mechanisms were
tested on the four-story map and all failed visual acceptance:

1. denser quadrature (2x2 -> 3x3/4x4): CPU-reference misses 746->142 at P1,
   but production A/B only sharpened edges; large openings remained; rejected;
2. constrained transverse conic: closed zero holes; changed no water/magma/sand
   conics; rejected;
3. continuous particle-core field: recovered 12,529 quarter-samples inside
   demonstrated support but only 147 of 5,026 small gaps; zero zero-alpha gaps
   closed; composite GPU median +36%; rejected.

Per-stage diagnostic: 4,985/5,026 gaps originate in insufficient raw density
before filtering; 32 label selection, 9 filtering, 0 contour. Marker rescues
2,768. Hable loses 2 samples per 196,432 (binary16). The protected 3x3 air
cavity stays open in every trial.

The blocking ambiguity: the space between distinct particle cores can be
continuous material or genuine air, and the single-frame particle surface has
no reliable signal to decide. Resolving it needs either a simulation-derived
continuous material field (e.g. the existing MPM grid volume/mass as an
occupancy input), a time-coherent surface history, or an explicit visual
limitation decision. All 13 rendering/coverage gates are green; Linux/Vulkan
verified; Windows/D3D12 unrun.

**Checkpoint 2: simulation accepted; rendering numerically compatible; visual
acceptance blocked.**
