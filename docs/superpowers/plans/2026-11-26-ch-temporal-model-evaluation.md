# Fine CH: what buys angular precision, and what buys a smoother two-cell field?

**Update at `bdd9159e`: [Artifact attribution](#artifact-attribution).** In the supplied screenshot the literal steps are three **display pixels**, not two world cells. There is a second, roughly two-cell **slope** signature. Start with a same-pose P1/P3 capture, not a new lighting solve or an unconditional change to the terrain reader.

**Decision: keep the eight-sector solve and instantaneous display publication. Test a spatial reader change first.** On a resolved, smooth 2D signal, bounded cubic reconstruction from the **same probes** reduced p95 spatial error from **0.23444 to 0.12359** with zero history. One native-cell-wide jitter plus EMA instead increased it to **0.27655** and introduced temporal variation. Moving the first harmonic to int16 improved its packing error from **0.0007932 to 0.0000023**, but total angular RMSE moved only **0.124691 → 0.124662**. Treat that as a separate display precision option, not the staircase fix. Do not port the coarse gather or the unsigned AC codec for this symptom (`spatial.txt:3–12`; `angular.txt:3–14`).

**Decision boundary:** first locate the offending pixels in ordinary terrain shading. If they lie in mixed/sink blocks where the reader rejects its taps, or in an already stepped native signal, a better smooth-field interpolant is the wrong fix. In a one-cell open corridor the model forces nearest lookup everywhere: **0.70887 maximum adjacent step**, unchanged by the proposed gated reader (`spatial.txt:24–25`). This is the principal risk, not a minor edge case to waive.

## Evidence and source key

Design evaluation at `dc790b93`; no engine change, build, runtime timing or engine test. [Commands, scripts and complete raw tables](../evidence/2026-11-26-ch-temporal-model/README.md). Below, `.py` and `.txt` citations are relative to that directory; shader citations are relative to `assets/shaders/`. `H` = `world_lighting_hrc.slang`, `C` = `world_lighting_ch.slang`, `K` = `world_lighting_codec.slang`, `G` = `grid_tiles.slang`, `I` = `world_lighting_inspect.slang`, `O` = `docs/oni_v22.slang`. `T`, `P`, `Pif` = `lib/engine/app/renderer/App.Renderer.WorldLightingPass.Transport.cpp`, `.cpp` and `.cppm` respectively (same `App.Renderer.WorldLightingPass` stem).

| Question | What the code actually does |
|---|---|
| What is fitted? | Two cone integrals per quadrant and native cell, not eight point lights. The bridge spatially sums up to four cells, normalizes by **four** cells and by π/4, integrates the eight piecewise-constant sectors against the basis, then zeros **both** m=4 components (`H:684–712,748–816,959–975`). The generic weighted Lanczos fitter (`C:36–47,143–159`) is **not** this bridge. The display uses open sectors plus local isotropic sink incident; feedback always uses the full unmasked projection (`H:823–859`). |
| Who consumes it? | Diffuse uses π and the transfer `1/(1+m²)`; terrain has its own directional contrast/clamp; specular can retain higher orders (`world_lighting_material.slang:35–88`). Terrain interpolates **decoded coefficients** before shading, with tap rejection/renormalization and a containing-probe fallback; one non-liquid particle path uses an unmasked sample (`G:825–883,1446–1453,2631–2641`). Inspection evaluates toward the pixel relative to the probe, and intentionally draws the lattice (`I:157–174,186–198,217–219`; compare `O:9697–9709`). A probe glyph is not a shaded-field error metric. |
| How often? | Cold full solve, then **one directional quadrant over the whole map**, not one spatial quarter of the probes. Other directional planes persist; the bridge dispatch covers the entire fine field. Accepted submission advances the quadrant and both read indices (`T:582–595,639–655,689–701`; `P:584–611`). |
| What is the prototype? | Probe sizes `2<<level`; dirs `4<<(2*level)`; level 1 = four-cell spacing, 16 direction labels. With supersampling enabled, `probeDir` rotates the angular offset by the **current global frame**; parent-centre jitter is disabled (`O:5854,6175–6185,6204–6234`). One member of each 2×2 parent group refreshes per frame, with cycling selection (`O:6117–6118,6260–6285,6426–6457`). The fine pass is full resolution at two-cell spacing (`O:6692–6707,9589–9596`). Stale parents can be interpreted with a newer angular phase. |
| Which jitter/parallax path? | **Dispatched `update`:** `Cascade(1)`, unjittered child, 4×16 gathers; ray leaves the **parent centre** and exits a box **centred on the child**, half-extent four cells, then the child-to-hit vector supplies the projected direction. A near trace is merged with far radiance. **Undispatched `update2`:** jittered child, four parents × sixteen bins, different near-segment endpoints, no box intersection; its `probeDir` arguments at line 6772 also differ from the declared `(probe,frame,phi)` order. These are not the same algorithm (`O:1940–1959,6204–6217,6739–6782,6796–6829,9593–9596`). Below **active** uses the dispatched geometry; **hybrid** explicitly adds the requested child jitter to that geometry, not a claim to execute `update2`. |
| Which fit, history and packing? | `project` is ordinary Δθ projection (`O:5904–5925`); `update` actually calls `Streamer.add/resolve`, subtracting weighted mean leakage and windowing AC once (`O:6027–6055,6064–6101,6825–6839`). EMA uses `lerp(new,prev,a)`; frame zero sets `prev=0, a=1`, hence writes black. The eight-word Radiance9 shares **one exponent across all 27 scalars including DC** and clamps negative mantissas to zero. It loads the packed previous result before every update (`O:6540–6548,6553–6578,6594–6604,6723–6736,6832–6839`). PPR instead shares an FP32 scale among signed AC only; DC has its own exponent (`K:17–21,139–155,163–167,179–221,262–274`). |

The supplied +X example (orders 2/3: 0.40/0.09 versus 0.00709) is **task-provided evidence**, not a measurement reproduced here; the first two values are irradiance while the last is a radiance step. The comparisons below use like units and the actual diffuse transfer. Neither dropping orders 2/3 nor using unsigned AC follows from that example.

## 1. Angular experiment

Truth: positive RGB background plus a rotating `exp(12(cos θ−1))` source (about 39° full width at half maximum) and an independently phased second harmonic. Eight source orientations, 1,024 reference angles, 2,048 midpoint samples per sector integral; spatially uniform within the four native cells in this isolation test. Coefficients use `Y0=1/√(2π)`, `Ym=1/√π`. The ideal rows are projections of the dense truth, not fits to bins. The diffuse reference transfers **all** Fourier orders, not just the orders the candidate can represent (`angular.py:16–55,133–164`; basis/reader: `C:4–14`; `world_lighting_material.slang:35–54`).

For PPR, centre `θs=(s−½)π/4`. Integration over the input sector attenuates a pure order m by `sinc(mπ/8)`; projecting the constant sector back against the basis contributes the same factor again (`sinc x=sin x/x`). No second Lanczos. For m=4 the centre cosines vanish and the sines alternate: one scalar Nyquist phase is observable, not a general cos/sin pair. Eight inputs → seven published real angular coefficients per colour, shortest represented period **120°**, sample pitch **45°**. Sixteen uniform direct bins give **22.5°** pitch, nine coefficients through order four, shortest represented period **90°** (not a 22.5°-wide resolvable CH lobe). At m=1,2,3,4 the gains are **.950/.811/.615/0** vs **.935/.757/.505/.234** for ideal 16-point Lanczos. Effective half-amplitude bandwidth is about m=3 for either; reprojection makes the parent directions nonuniform. Four parents are **64 weighted observations**, not 64 independent azimuths at the child (`angular.txt:17–21`; `H:748–816`; `O:6803–6829`).

`angular.py:31–55` evaluates the equivalent uniform-centre matrix in double (constant subtraction cancels analytically); `H:781–811` uses rounded tabulated directions and a recurrence. Results compare quadrature, codecs and reconstruction, not last-bit agreement with a Slang backend.

For the gather, start at child (21,21), find parents at four-cell spacing with bilinear weights, read half-precision far radiance at each parent's last refreshed direction, project toward the box exit using its current direction, weight by `w_parent × 2π/16`. The zero-mean correction is `Σ w (L−L̄) cos(mθ)` (and sine); without it uneven angles turn a constant into AC. Each parent supplies an analytic far field, the near segment is transparent (`Lnear=0,Tnear=1`); neither visibility traversal nor the rest of the cascade is simulated. The second **wall** fixture assigns radiance to hit locations on the child's fixed box instead of to directions at infinity. This tests a circumstance where parallax should help. Double-precision geometry/accumulation, shader-equivalent decoded-value rounding, not bit-exact GPU math (`angular.py:25–80,82–144`; `O:957,2656–2671,4115–4130,6236–6240,6803–6829`). Fresh direct 16-bin rows are controls, not predictions for modifying the HRC draw.

**Measured RGB RMS** (linear units; eight orientations × frames 64–127; EMA pole .75 unless “raw” or direct). *Model* compares float reconstructed radiance to truth; *packing* compares the encoded history to the float history with the same inputs; *total* compares the encoded publication to truth. These errors are correlated; do not add their magnitudes. Last column is in diffuse **irradiance** units, in-plane, before terrain-specific contrast. Raw time-mean bias, temporal SD before/after packing and first-order-only packing errors: [`angular.txt:1–16`](../evidence/2026-11-26-ch-temporal-model/angular.txt).

| Method | Model | Packing | Total | Irradiance RMSE |
|---|---:|---:|---:|---:|
| Ideal signed CH, orders ≤3 / ≤4 | .11132 / .07261 | 0 | .11132 / .07261 | .01742 / .00776 |
| Eight true sector integrals, int8 | .12466 | .001324 | .12469 | .03453 |
| Same, m1 int16, m2/3 int8 | .12466 | .001060 | .12466 | .03428 |
| Fresh direct 16, unwindowed / Lanczos | .07261 / .12271 | 0 | .07261 / .12271 | .00776 / .04119 |
| Active parent gather, float / Radiance9 | .17414 | 0 / .12344 | .17414 / .24674 | .08083 / .20959 |
| Hybrid jitter, raw float / EMA float | .19059 / .18849 | 0 | .19059 / .18849 | .09464 / .09069 |
| Hybrid EMA, sign clipping only / actual Radiance9 | .18849 | .11446 / .11450 | .25148 / .25149 | .21138 / .21154 |
| Finite wall, uncorrected / corrected direction, float EMA | .17563 / .13249 | 0 | .17563 / .13249 | .08899 / .05758 |

Three consequences:

1. **Extra first-order bits work exactly where spent.** Proposed 32-byte display layout: RGB9E5 DC (4), FP32 common AC magnitude M (4), six signed 16-bit components (12), twelve signed 8-bit components (12). Steps `M/32767` and `M/127`; nearest-even, endpoints symmetric, all-zero AC special case. The first-order step is 258× smaller; the actual first-order error drops from .0007932 to .0000023. DC and higher-order error remain, as does the sector model error. Neither variant changes angular bandwidth or convergence: one fit for the supplied eight integrals, up to four warm accepted attempts for all integrals to refresh (`angular.py:46–75`; `angular.txt:5–6,22–24`; `T:582–595`).
2. **More angles can help, but where they come from matters.** The ideal extra pair lowers the truncation floor by 35%; an unwindowed direct 16-point control nearly attains it. Windowing trades ringing for attenuation, and parallax trades far-field angular consistency for finite-hit alignment. The wall control improves 25% with correction; the distant-source active gather is worse than the eight-sector bridge even before packing. A level number or more parent reads does not establish a better reader (`angular.txt:3–16`).
3. **EMA removes variation, not directional bias.** For the hybrid, float temporal SD falls .03131 → .01327; RMS bias stays .18800 → .18802. Negative CH coefficients encode real orientations even when every radiance sample is positive. The clip-only row nearly reproduces the whole Radiance9 error; averaging longer cannot restore a sign that storage cannot express. Time-to-90% for a fresh fixed float coefficient at .75 is nine updates; packed history may stick short of the target (below). There is no count of frames at which the coarse fit converges to the continuous ground truth (`angular.txt:11–14`; `spatial.txt:35–39`).

## 2. Staircase experiment: measure shape and flicker separately

Periodic 32×32-native-cell patch, smooth diagonal and oblique irradiance waves, sampled at cell centres, averaged over each 2×2 block, reconstructed at ¼-cell pitch. Periodic extension isolates interior lattice error. A jittered fractional gather bilinearly reads the **existing native samples**; an oracle can instead query the continuous field. In both cases a history is attached to the original probe index and read at its original centre. There is no phase-aware reprojection onto a finer field. The candidate cubic is separable four-point Catmull–Rom per axis clamped to the min/max of the central four values; its exact weights are in `spatial.py:31–48`. Scalar linear units; no surface shading, RGB clipping, exposure, display transfer or movie capture (`spatial.py:5–79`). This tests the reconstruction premise, not the cause of a particular screenshot.

Define residual step height as p95 `|cycle-mean reconstruction − smooth truth|`; this includes loss of contrast. To distinguish a softened but wrong field, also measure **knot95**, p95 excess change of slope across probe lines, subtracting the true second difference, in irradiance/cell. An all-open bilinear field has corners in its slope, not literal jumps in its value. Literal jumps are measured separately for containing-probe fallback. **Sparkle** is per-pixel temporal RMS about its own 16-phase mean. 256 settling updates, then 16 measured; phase sequence is the prototype's golden-ratio x and bit-reversed y, not `i/16` in x (`O:1102–1116,9178–9183`; `spatial.py:50–80,104–111`).

| Displacement gain / pole / reader | Mean-field RMSE | p95 height | knot95 | Sparkle |
|---|---:|---:|---:|---:|
| 0 / 0 / bilinear | .11779 | .23444 | .41806 | 0 |
| 0 / 0 / bounded cubic | **.06303** | **.12359** | **.10205** | **0** |
| ½ / .75 / bilinear | .12932 | .25478 | .39916 | .00901 |
| 1 / 0 / bilinear | .14098 | .27655 | .38204 | .07999 |
| 1 / .50 / bilinear | .14098 | .27655 | .38204 | .03498 |
| 1 / .75 / bilinear | .14098 | .27655 | .38204 | .01797 |
| 1 / .9375 / bilinear | .14098 | .27655 | .38204 | .00448 |
| 2 / .75 / bilinear | .16459 | .32055 | .34385 | .03595 |
| Continuous oracle / 1 / .75 | .12576 | .24831 | .40456 | .01904 |
| Literal double subtraction / 1 / .75 | .24341 | .45326 | .39314 | .01884 |

Source: [`spatial.txt:1–13,20–25`](../evidence/2026-11-26-ch-temporal-model/spatial.txt). Gain 1 is roughly ±½ cell per axis (one-cell-wide span); usual rows centre the finite pattern by subtracting its measured mean. Literal `taa_offset−0.5` has a mean displacement of **(−.552245,−.531250)** cells, not zero. The non-jittered error decomposition is revealing: linear interpolation of **point** probes alone costs .09347 RMS, the filtered samples differ from that reconstruction by .02792, RGB9E5 adds .00082, total .11784; for bounded cubic those numbers are .03790, .03212, .00100, total .06312. The pencil-and-paper linear field control is exact for affine data at zero jitter: the symmetric 2×2 average equals the centre and the bilinear weights reproduce the plane. Nonzero error on the waves measures curvature/aliasing, not a quantized-coordinate bug.

### Spatial and temporal frequency response

For a spatial mode `exp(i 2π f·x)` with `f` in cycles/native cell, displacing the sample by `d_t` multiplies it by `exp(i 2π f·d_t)`. For exact 2×2 native averaging the box factor is `cos(πfx)cos(πfy)`; separable linear reconstruction on pitch two multiplies the fundamental by `sinc(2πfx)² sinc(2πfy)²`. For fractional native interpolation replace the exponential on each axis by `exp(i2πf floor(d))[(1−frac(d))+frac(d)exp(i2πf)]`. Sum over phases and divide by 16 to obtain the static mean displacement factor. Copies of the spectrum are spaced **0.5 cycles/cell** apart; the unique baseband ends at **0.25 cycles/cell** per axis, unchanged by storing the average at the same sites. These are derived responses of this fixture (`spatial.py:81–92,112–119`); background on sampling and tent reconstruction: [PBRT, Sampling Theory](https://pbr-book.org/4ed/Sampling_and_Reconstruction/Sampling_Theory).

| Jitter gain | Axis gain at 1/8 | At 3/16 | Fundamental half-amplitude period (cells) | Above-band 5/16 input: folded 3/16 / true 5/16 amplitude |
|---:|---:|---:|---:|---:|
| 0 | .749 | .511 | 5.25 | .342 / .123 |
| ½ | .721 | .471 | 5.55 | — |
| 1 | .693 | .431 | 5.85 | .222 / .080 |
| 2 | .638 | .351 | 6.49 | .102 / .037 |

`spatial.txt:14–19,26–29`. Jitter attenuates both the alias and the wanted signal; it **slightly reduces slope kinks by blurring**, adds periodic variation, and loses effective resolution. Longer EMA smooths the variation without improving the static mean. This is not equivalent to assigning sub-probe samples to distinct locations and reconstructing them there.

For accepted updates `y_t=(1−a)x_t+a y_(t−1)`, so `H(z)=(1−a)/(1−a z⁻¹)`, step residual `aⁿ`, mean age `a/(1−a)`. White independent noise variance is multiplied by `(1−a)/(1+a)` (sum of squared impulse weights); **N_eff=(1+a)/(1−a)** counts independent observations only. At `.75`, measured iid SD ratio **.378**, but gain at the 16-phase fundamental is **.595**, at quadrant frequency ¼ it is **.200**, and at Nyquist **.143**. Apply this temporal transfer to the spectrum of the modulated input, not as an extra spatial resolution multiplier (`spatial.txt:35–44`; derivation above; [EMA frequency response](https://blog.mbedded.ninja/programming/signal-processing/digital-filters/exponential-moving-average-ema-filter/)).

**Resonance here is deterministic phase locking, not an unstable IIR.** If jitter is attached to newly solved directions and indexed by accepted frame mod 16, each quadrant sees only four phases (stride four); their mean y offsets are **−.375,+.125,−.125,+.375** cells (`spatial.txt:30–34`). If jitter is only a bridge read, all probes see all phases, but six of eight bins are reused each warm attempt (`T:582–595`; `H:969–975`): they are not independent new transport observations. If ever tested, index by accepted publication, keep rejects/holds stationary, use a centred sequence and advance per refreshed quadrant/full-cycle rather than locking its directional updates to one residue class. Matching a fixed sequence is deterministic for a given accepted input/elapsed-time sequence; varying Δt still changes `a`. Do not count rendered frames as accepted updates.

### Time cost: static world versus changes

Both an analytic scalar step and an actual eight-integral on/off lobe step were run. The latter refits the full accumulated eight-bin cache every accepted attempt, updates two adjacent bins, packs/reads the history each time and takes worst case over starting quadrant, source orientation and toggle direction. Residual = angular RMS distance to final packed publication divided by initial distance, **not** global transport settling time (`angular.py:190–212`; `angular.txt:22–27`; `spatial.txt:35–39`).

| Pole | N_eff / mean age | Fresh float t90 | Equal four-bin-pair ramp t90 / last quadrant only | Actual packed lobe t90 | Lobe residual after 4 / 8 attempts |
|---:|---:|---:|---:|---:|---:|
| 0 | 1 / 0 | 1 | 4 / 4 | **4** | 0 / 0 |
| .50 | 3 / 1 | 4 | 6 / 7 | 7 | .429 / .028 |
| .75 | 7 / 3 | 9 | 10 / 12 | **11** | .676 / .214 |
| .9375 | 31 / 15 | 36 | 38 / 39 | **41** | .907 / .701 |

The prototype specifies `a=exp(−2Δt·learning_rate)` (`O:6832–6839`), not a fixed convergence rate for PPR. Example only: .75 corresponds to 8.63/s at 60 accepted updates/s; 11 updates are ~183 ms versus ~67 ms for four. At 30 accepted updates/s with a fixed .75 pole they are ~367 ms versus ~133 ms. At fixed learning rate instead, recompute the pole from accepted active Δt. Packed Radiance9's unit-DC step stalls at **.99424** for .75 and **.97554** for .9375 after 256 updates (`spatial.txt:38–39`). Even a static world need not converge to the float target under repeated quantization.

For digging/placing, old visible illumination may belong to the wrong side of a newly opened/closed wall; changing a mask does not undo old light already in history. A moving particle sampling a world-space history samples the lighting where it **is**, not history attached to that particle; a moving occluder/emitter can leave a trail of order `speed × mean age` cells (e.g. 3 cells at 1 cell/accepted attempt and .75). Non-emissive motion through a stationary field alone need not leave any lighting ghost. A whole-field reset on lamp change addresses lag only if all relevant angular inputs are fresh; resetting every frame for moving inputs also defeats accumulation. These are workload implications of the measured filter and sampling path (`spatial.txt:35–39`; `H:823–859`; `G:2631–2641`), not game measurements.

## 3. Resource and transport decision

Logical bytes/trips, **not DRAM bandwidth or GPU timings**. MiB = 2²⁰ bytes. 1,048,576 native cells; 262,144 fine records × 32 B = 8 MiB/field. Current display pair + feedback pair = **32 MiB resident**, two candidate writes = **16 MiB/attempt**. The sector cache is 8 × 12 B/native cell. See `lib/engine/app/renderer/App.Renderer.WorldLighting.cppm:30–35,56–64`; `T:96–97,274–300,653–673`; calculated counts: [`cost.txt:1–14`](../evidence/2026-11-26-ch-temporal-model/cost.txt).

| Option | Additional storage / logical traffic | Work that changes |
|---|---|---|
| Current eight / mixed display precision | Same 96 MiB sector cache, write 24 MiB warm / 96 cold; full fit reads 96 MiB all-open; same 16 MiB candidate writes. Mixed layout adds no bytes. | 32 sector RGB reads/fine probe per full fit. Effective 8×3 order/bin pairs (cos+sin per pair); source currently loops 8×4 then zeros m4. Mixed display requires its own encode even in all-open case; share the float fit, not feedback bytes. Mixed blocks today may fit again over their open cells (`H:759–779,792–816,830–858`). |
| Eight + displaced gather + EMA | For a standalone history pair **+16 MiB**; using the **existing display pair** as accepted history/candidate needs **+0 resident** and +8 MiB prior-display read. If retaining an independent raw display pair and writing a distinct filtered candidate, also count +8 MiB candidate write. | Up to 9 distinct native cells × 8 sector reads for shifted bilinear 2×2 footprint = 216 MiB display gather before reuse, **in addition to** unshifted feedback fit if independent. 21 useful scalar lerps/probe for DC+orders 1–3 (27 for full order 4), history unpack, pack, mask/epoch decisions. Jittering coordinates only in `sampleFineCH` would wobble the image without acquiring new native inputs (`H:759–779,823–859`; `G:843–877`; `cost.txt:8–11`). |
| Sixteen native draw sectors | A 16-plane replacement is 192 MiB; writes 48 warm / 192 cold, full display fit reads 192. These are **display-layout** figures; if an independent eight-plane cache is required for unchanged feedback, budget both instead of claiming the 16 replace it for free. | Four real sectors/quadrant instead of two; 16×4 order/bin pairs/probe, more cone integrals, near/far work and bandwidth. Splitting or duplicating an existing sector supplies no new observation. `hrcDrawSides` consumes two level-0 directions; coarser HRC uses slope bins with `atan` widths, not uniformly spaced prototype directions (`H:384–396,693–710`; `T:302–310`). |
| Sixteen via prototype level 1 | 65,536 parents × 16 × 8 B packed half4 = **8 MiB** for that level alone; full init 1,048,576 directional records, 262,144 records per quarter refresh. Full fine gather = **16,777,216 parent reads, 128 MiB** before caching + history read and output write. Additional to PPR's accepted feedback if bolted on. Prototype itself updates its one packed fine array per probe (`O:6122–6151,6428–6457,6723–6736`). | 4×16 = 64 box exits, normalizations, near-segment traces/merges and weighted basis samples per fine probe: **16.78M segments**, 256 order/bin pairs/probe plus normalization sums and window. Parent generation also costs work. PPR level 1 is not a drop-in square atlas: width halves with level, staggered/parity rows, four directions **per quadrant**, half radiance stores and down-sweep ping-pong. Retaining/exporting the right level, frames, widths and near visibility would need a separately qualified reader input (`H:384–412,585–599,638–651`; `T:248–267,626–643`; `O:6803–6829`). |
| Bounded spatial reader | **No added field, history or bridge traffic.** Worst case four → sixteen 32-byte CH records per shaded sample (**128 → 512 B** logical before cache). Footprint qualification may inspect up to 16 blocks × 4 native cells instead of 4×4 (`G:825–869`). | More interpolation ALU; naive 2D nine-triplet weighted sums would be 108 → 432 scalar products/sample. Separable implementation, known-zero m4, cache behaviour, eligibility rate and fragment count determine actual cost; measure the shaded pass, not just the bridge (`cost.txt:12–14`). |

For scale, at an assumed **60 accepted attempts/s** the all-open baseline accounts for `(24+96+16)×60/1024 = 7.97 GiB/s` logical sector writes, bridge sector reads and CH writes alone. Reading one extra packed history adds **0.47 GiB/s**. The coarse option's 128 MiB of parent reads alone represents **7.50 GiB/s**; a fully independent jittered 216 MiB gather alone represents **12.66 GiB/s**. Excludes masks, exposure, shading, down-sweep, other transport resources and any savings from cache/coalescing (`cost.txt:1–14`).

**Feedback is not optional history.** `T:467–489` binds **accepted `m_hrc_feedback_ch`** as `g_fine_ch` for transport. Medium scatter reads prior DC; hit-face return reads DC + first harmonic (`H:312–345,418–454,461–474`). A display field contains a different sink term (`H:830–858`). Reusing it, changing feedback decode precision, or holding feedback while sectors continue to change would alter the accepted bounce iteration, wall returns and edit response. For illustration, scalar `F_n=S+gF_(n−1)` with EMA inserted has pole `a+(1−a)g` instead of `g` (substitute the recurrence): at `g=.5,a=.75`, `.875` vs `.5`, 18 vs 4 iterations to 90%. Caching can freeze feedback outright; feeding display incident into it can count presentation light as transport. This is an illustrative linear iteration, **not** a measured PPR gain or a claim of instability. Retain the two independent publications and their existing acceptance/fence semantics (`P:560–591,608–614,1160–1166,1184–1186`).

## 4. Staged implementation and gates

1. **Attribute before enabling.** On a fixed camera and accepted publication compare linear-light terrain to a native-cell reference from the same sector integrals/display incident, separated into all-open, mixed, all-sink, rejected-tap and containing-fallback pixels. Record the step along with side-by-side normal shading; turn off probe inspection. Check whether it follows probe-centre lines, containing-block boundaries, native data, or material silhouettes (`H:748–779,830–858`; `G:825–883,1451–1453`; `I:186–198,217–219`). Use prepared fixed layers for attribution, not a different transport solution.
2. **First reader trial:** at `G:843–883` (`sampleFineCH`), same probe origin/centres; decode a 4×4 neighbourhood on eligible smooth, all-open interior terrain. Interpolate each signed coefficient in float with the tested separable weights; bound each channel to the central four samples. Preserve exact constant and centre values; edges, any sink/rejected tap or missing stencil use the current four-tap/containing rule. Scope the initial trial to the terrain caller `G:1451–1453`; the `true` argument on the particle path does not mean “all neighbouring probes open” (`G:2631–2637`). `C:162–185` (`angularMean`) is a separate DC-only reader, also used by `grid_background.slang:134`; only trial a matching DC reconstruction there if the diagnosed complaint is on that reader. Leave `C:75–159` fitting/windowing alone. No new `hrcBridgeCH` resource for the reader trial. Clamping scalar channels bounds coefficients, **not** all directional evaluations: test rotated signed lobes and light-tight walls in shaded output.
3. **Independent precision stage, only if a display error budget needs it:** `H:753–818` (`hrcProjectCH`) can skip the Nyquist calculation, still explicitly produce zero m4 and identical lower coefficients/DC; preserve recurrence/rounding for feedback. At `H:823–859` (`hrcBridgeCH`) retain the old `packCH` for `g_hrc_feedback_ch_out`, encode a distinct display record from the unquantized fit; keep the all-sink DC path and mixed `open_mask`/incident normalization. For all-open share `CH`, not `PackedCH`; keep reduced fixtures' documented output contract (`H:830–855`). Introduce an explicitly distinguished display codec at `K:17–21,139–155,179–221`; CPU mirror/round trips at `lib/engine/app/renderer/App.Renderer.WorldLighting.cppm:30–45` and `App.Renderer.WorldLighting.cpp:156–217` (same directory). Words 0/1 = DC/M, words 2–4 = m1 cos/sin RGB as six little-endian signed halfwords, words 5–7 = m2/m3 cos/sin RGB signed bytes, m4 decoded zero. Preserve zero-scale/DC inspection; switch only display bindings/decodes (`G:298,843–878`; `I:115–122,157–174`; `C:167–185`). Keep the two resource arrays (`Pif:446–447`), allocation stride, candidate/accepted indices and SRV/UAV transitions (`T:274–290,653–701`; `P:591–611,1160–1166`). A common 32-byte stride does **not** make the old/new decoders interchangeable.
4. **Only reopen temporal/16-direction work on different evidence.** If testing EMA, bind accepted display SRV alongside candidate UAV at `T:653–678`; cold start copies fresh, never uses stale same-index history. Advance phase and history on accepted submission only; invalidate on world replacement, lighting step and changed visibility (including affected neighbours); compare against the unfiltered *same accepted inputs*. Per-quadrant epoch/age or full refresh is necessary before calling an edit response fresh. Do not jitter/mask feedback or overlay glyph coordinates. For a true 16-direction trial, require fresh independent bins, correct bin widths/parent phase, signed coefficients, and a near/far test before considering GPU cost. The direct-16 control is evidence for evaluating angular bandwidth separately, not permission to change transport.

**Proposed acceptance gates** (fixture-specific decision thresholds, not existing engine budgets):

| Gate | Pass condition |
|---|---|
| Angular | On this oriented RGB corpus, total radiance RMSE ≤.125 and diffuse RMSE ≤.035. For mixed precision require first-order-only packing RMS ≤.000005, full packing RMS ≤.0011, no loss of m2/m3, zero m4, no sign reversal; zero AC on a uniform field. Any more expensive angular architecture must improve **both** errors by ≥15% versus current on representative near/far cases before adoption. |
| Spatial | On the smooth fixture require p95 residual ≤.15, excess knot slope p95 ≤.15/cell, packed total RMS ≤.075, fixed-input temporal RMS ≤.001 (`spatial.txt:4–10,20–23`). On the actual offending terrain require ≥25% reduction in measured step against the native reference; no leakage or darkening relative to existing wall/one-cell-strip fallback. A metric win restricted to a different receiver class fails. |
| Response and isolation | With frozen transport inputs, all changed sectors visible within **four accepted attempts** warm, first cold full publication immediately usable, ≤10% lobe residual at attempt four, no history trail on off/on/off or wall replacement. In an engine replay compare every feedback record, quadrant index, scalar output and acceptance/hold sequence byte-for-byte to baseline; lamp/dig and moving-particle comparisons use the same transport snapshots, not a four-attempt promise about physical multibounce settling. |
| Cost | Zero extra persistent fields for the recommended trial, 32 B/probe. Measure matched fixed-camera shaded-pass and whole-frame GPU times on target backends, in eligible and mask-heavy scenes; require the measured increment to fit the owner's frame budget before enabling. Record tap eligibility, not just a favourable bridge time. No GPU budget headroom or visual win on a live scene is established by these experiments. |

**Release choice:** retain today's publication until the reader trial passes the spatial and cost gates on the reported scene. Where the smooth-reader assumption holds, there is a measured route to substantially lower staircase residual with no temporal debt. Where it fails, the first decision is which spatial information the display reader is missing—not how long to average the same probes.

## Artifact attribution

**Verdict for this capture:** two scales coexist. The **value staircase** is aligned exactly to a 3×3 **presentation-texel** grid in both visible regions. The wider shadow to the right of the panel has **changes of slope**, approximately every 40 px (1.94–1.97 native cells), consistent with a two-cell bilinear field. It does **not** resemble a containing-probe value held for 41 px. The screenshot cannot identify which reader produced those slopes or whether the same coarse pattern dominates the hidden part between the pillars. Do **not** adopt level-1/16-bin + jitter + EMA for either observation.

### What was measured

`out/build/clang-rel/game/captures/ppr-2026-11-25-174731-ppr_frontier-lighting_lab-s42.png`, SHA-256 `9a1dd9a5fbc00afb24dfa25bccdbb0101754230efa935c84f8b79fe1725eee8d`. Sidecar `.txt:2–6`: `ppr_frontier:lighting_lab`, seed 42, 1024 cells at 0.333333 m, camera (38.386, 29.845) m, half-height 5.838 m. For the 1280×720 image this gives **20.555 px/cell, 41.110 px/probe**. Upper-left origin; coordinates below are half-open. The main ROI **x=966:1272, y=240:522** is the unobstructed shadow gradient **right of the right pillar**, not the inter-pillar gap. A second ROI **x=270:744, y=684:720** is directly **between** the pillars below the panel. It spans only 36 px vertically (<1 probe period), with p5–p95 Y=.00844–.01317. No measurements through the translucent panel; no extrapolation of a 40-px period from that narrow strip (`artifact.py:8–30,86–127`; `artifact.txt:1–6,43`).

![Annotated right-hand shadow, four-times inset and direct inter-pillar strip](../evidence/2026-11-26-ch-temporal-model/shadow-annotated.png)

The [lossless measurement ROIs](../evidence/2026-11-26-ch-temporal-model/shadow-rois.png) are bundled so the experiment runs without the ignored build directory. [Raw measurements](../evidence/2026-11-26-ch-temporal-model/artifact.txt) and [simulation output](../evidence/2026-11-26-ch-temporal-model/artifact_model.txt). Reproduce from the evidence directory:

```sh
python3 -B artifact.py > artifact.txt
OPENBLAS_NUM_THREADS=1 python3 -B artifact_model.py > artifact_model.txt
# Optional: re-extract the atlas losslessly from the original.
python3 -B artifact.py --source ../../../../out/build/clang-rel/game/captures/ppr-2026-11-25-174731-ppr_frontier-lighting_lab-s42.png
```

Python, NumPy and Pillow. Inverse sRGB per channel for `s=byte/255`: `s/12.92` below .04045, otherwise `((s+.055)/1.055)^2.4`; `Y=.2126R+.7152G+.0722B` ([sRGB transfer and luminance](https://www.w3.org/TR/WCAG22/#dfn-relative-luminance); `artifact.py:28–42`). All heights are **linear display code values on 0–1**, not HDR irradiance upstream of tonemapping. The source presentation path chooses a resolved texel by integer division of window position by P, then outputs single sRGB encoding (`assets/shaders/present_scene.slang:68–99`); `game.pixel.scale` defaults to 3 but is configurable (`game/Game.Config.cppm:276–285`). The sidecar doesn't record P; the lattice was measured, not inferred from the default.

| ROI / boundary orientation | Distance | Linear value change on grid: median / p95 / max | Evidence |
|---|---:|---:|---|
| Right, horizontal lines (scan down, mostly along gradient) | 3 px = .146 cell | .001600 / **.004169** / .006733 | 89.7% of on-grid RGB edges change |
| Right, vertical lines (scan right, mostly across gradient) | 3 px = .146 cell | .000099 / **.001837** / .002962 | 52.8% change |
| Inter-pillar strip, horizontal lines | 3 px grid | 0 / **.000420** / .000694 | 34.2% change |
| Inter-pillar strip, vertical lines | 3 px grid | 0 / **.000570** / .001427 | 27.0% change |

In each ROI **every** changed RGB edge starts a new `x mod 3 = 0` column or `y mod 3 = 0` row. The other **137,808** tested neighbour pairs have exactly equal RGB; these are true plateaus in the PNG. Grid pitch is distinct from *colour-run length*: in the dark strip several grid boundaries can pass without changing any 8-bit channel. Across each nonzero edge the one-pixel second difference has an opposite-sign pair (`+ΔY,−ΔY`) because each side has at least three repeated pixels (`artifact.py:33–42`; `artifact.txt:3–6`). The **shadow contour** itself is oblique: Y=.09 crosses from (990,330.2) to (1242,396.3), **14.9° down from horizontal**; neither the rectangular blocks nor the larger horizontal knees follow that isophote (`artifact.txt:34–42`).

**After collapsing those replicas**, average the original x=969:1017 strip; at each remaining y fit independent lines to the four resolved samples on each side (offsets 3–12 px). Select peaks of absolute slope change without imposing a 41-px period; 18-px nonmaximum suppression and a .000045 Y/px slope-change floor. The **chord residual** is `[Y(y−9)+Y(y+9)]/2−Y(y)`, a signed second-difference height. The **intercept gap** is the estimated discontinuity at the fitted knot, not the downward change across an entire probe (`artifact.py:45–61`).

| Knot y | Previous spacing px / cells | Slope above → below (Y/cell) | Chord residual Y | Extrapolated intercept gap Y |
|---:|---:|---:|---:|---:|
| 283 | — | −.01196 → −.02967 | −.003401 | −.000211 |
| 325 | 42 / 2.04 | −.03209 → −.02595 | +.001060 | +.000531 |
| 364 | 39 / 1.90 | −.02646 → −.01006 | +.003074 | −.000096 |
| 406 | 42 / 2.04 | −.00976 → −.00402 | +.000788 | +.000422 |
| 442 | 36 / 1.75 | −.00415 → −.00219 | +.000297 | −.000137 |
| 484 | 42 / 2.04 | −.00222 → −.00113 | +.000154 | −.000070 |

`artifact.txt:7–28,29–33`. Fitted pitch **39.94 px** here and **40.54 px** at x=1065:1113. The shared strong y=406 knot stays horizontal across the strips; other matching peaks drift 0–6 px over 96 px in x. The middle strip also resolves a weak y=304 knee, two **21-px** spacings rather than one 42; the data do not justify calling every peak a probe line. With an ideal unshifted orthographic camera the first strip's knots fall **4.4–10.7 px before** predicted odd-cell probe centres, not exactly on them, and 9.8–16.2 px after the closest containing-block edges. Resolution of this locator is one 3-px sample plus fit/registration uncertainty. Background layer receivers can shift the CH coordinate by up to one native cell (`assets/shaders/grid_background.slang:120–134`); do not use that fact to claim registration without the actual receiver coordinates.

**Class test:** 3-px changes near coarse knots have median .001430 Y; well *inside* the coarse intervals they still have median .001445. A constant containing probe in a constant material would instead remove the interior gradient and concentrate the change at the boundary. Here the coarse fits have nonzero slopes on *both* sides and intercept gaps ≤.000531 in the main strip. The coarse feature matches the **shape** of all-open bilinear slope breaks, not the first report's .70887 literal corridor jump; its .41806/cell slope figure is also **not** a display-luminance prediction. Both prior values are in synthetic field units (`spatial.txt:3–5,24–25`); no inverse scene exposure or unique native input is recoverable from this composited PNG. A pre-stepped native input smoothed by a reader, or several layers multiplied together, can produce similar knees. In particular, if the sampled surface is background, it uses bilinear **DC only** via `angularMean`, with no terrain sink rejection; foreground terrain can use `sampleFineCH`'s rejected-tap fallback (`assets/shaders/grid_background.slang:125–134,164–180`; `C:162–185`; `G:853–882`). A receiver-ID/occupancy capture is required to distinguish them.

In the **actual inter-pillar gap**, averaging its 36 exposed rows and scanning horizontally over x=297–705 gives only two peaks at the same detection threshold (x=358,388, **30 px apart**) and p95 absolute chord residual **.000182 Y**. That is **not** a repeated 41-px staircase there (`artifact.txt:43–44`). It does not exclude one in the occluded gradient.

### Counterfactuals at this pose and contrast

Fit a smooth oblique logistic to a sparse subgrid of the unmasked right ROI; fitted contrast **.16941 Y**, dark level **.02003**, y50 at x990 **320 px**, edge slope **.25**, transition scale **37 px**. Held-out Y RMSE **.00504**: this specifies a comparable penumbra, **not recovered ground truth or a replay of the two pillars** (`artifact_model.py:7–34`; `artifact_model.txt:1`). Use the measured S=20.555 px/native cell, two-cell publication sites, aligned to the y=364 knee; compare the counterfactual to its own known smooth input *before* presentation. Three conditions: ordinary bilinear; always-rejected nearest containing probe; or a native shadow whose oblique edge height is rounded to whole cells before projection. Only the last changes the input field. The native case is one possible geometry error, not evidence that PPR makes that error.

Eight-sector DC uses the spatial 2×2 native average (separable envelope; the directional field's angular mean is one). The eight-bin jitter control shifts that gather by the centred 16-phase sequence. The prototype hypothesis uses four **four-cell** parents × 16 rotating directional samples, FP16 far radiance, exits from the parent to the child-centred box, weighted Δθ, mean-corrected/windowed order-4 projection, packed Radiance9 history, and pole .75. “Literal” uses `taa_offset−.5`; the centred control removes its half-cell bias. Transparent near segment and synchronized parent refresh deliberately isolate gather/reader effects; this is favourable to the parent method. The probe history is fixed in world space; 80 warm-up updates, 16 scored (`artifact_model.py:49–105,107–151`). For this background-like receiver the box correction changes AC **but cannot change DC for fixed radiance/weights**; a different near hit could. At matched origins 4 and 16 directions recover the analytic DC to <3×10⁻¹⁷; this is not a claim that four bins resolve order four (`artifact_model.txt:19–20`; prototype dispatched vs proposed jittered variant: `O:6739–6782,6796–6839,9593–9596`).

| Step origin | Current 8 | 8 + jitter/EMA | 16 parent + jitter/EMA, literal / centred | Bounded cubic, 8, no history | What persists |
|---|---:|---:|---:|---:|---|
| Bilinear reconstruction | .002910 | .003433 | .013915 / .008640 | **.001104** | p95 excess slope at probe lines .00800 → .00772 with eight+jitter, **.00020** with cubic |
| All-rejected containing lookup | .018311 | .018145 | .023697 / .019212 | **.018311** | Max boundary jump **.04496 → .04435 / .04266** (8-jitter / literal 16); cubic bypassed, still **.04496** |
| Already stair-stepped native edge | .006856 | .006652 | .010201 / .011382 | .007007 | Native error starts at .00976; blur can reduce a residual but cannot identify the missing edge position |

Values are p95 `|cycle-mean display surrogate − fixture truth|` in Y; per-frame sparkle, boundary jumps and slope metrics in `artifact_model.txt:2–18`. The centred 16-bin version does not reverse the open-field ranking. The slight jitter improvement for already wrong inputs is **not** zero error: unlike an all-open cubic gain, it trades bias for blur and adds temporal variation. In a fourth control *even the perfect smooth field* through P3 has p95 vertical grid jump **.00341 Y** and exactly zero off-grid changes, comparable to the photograph's **.00417**. At P1 the same field has .00114 Y per-pixel p95 on those lines and changes also occur between them (`artifact_model.txt:22–23`). No CH upstream of that final replication can add distinct samples inside a P3 block. The still contains no temporal information; the best available toggle comparison remains **4 versus 11 accepted attempts** (no EMA vs .75), not a latency measured from this PNG (`angular.txt:22–27`).

### Revised decision and one next action

**Take a registered P3/P1 capture pair with Performance closed.** Pause at the same state (capture shows 13 s); keep the sidecar's world, seed, camera, zoom, framebuffer, sky, exposure, materials, sharpening and other post settings fixed. Hold the accepted lighting publication if possible; record its index, exposure and temporal settle state. Toggle only `game.pixel.scale` (UI/config: `game/ui/ColonyPanel.cpp:663–667`; `game/Game.Config.cpp:261–262`). Examine both full inter-pillar gap and the two historical ROIs. This is cheaper and more discriminating than implementing the proposed parent gather. **If the objection disappears at P1, it is a presentation choice: use P1 for this view or address presentation quality, not CH.**

If a broad staircase survives at P1, capture the same frozen frame's **pre-presentation linear field, receiver ID, actual CH sample coordinates, surviving tap count/weight and containing-fallback bit**, plus the unaveraged native sector/DC display terms. A probe-centre/occupancy overlay at identical registration is a useful first approximation; it does not alone show which taps a shader rejected. Plot shaded output and a same-side native reference along identical image lines (strong y≈283 and 364 in the right ROI; newly visible gap separately). Then:

- **Open or background, smooth native reference:** trial bounded reconstruction on the *identified* reader (`C:167–185` for background DC, `G:843–883` for terrain). Leave CH publication and transport instantaneous. Gate on ≥**25% reduction** of reference-subtracted p95 knot residual versus same-P1 baseline on the offending pixels and no increase in linear Y p95 error; don't flatten the real shadow to win. On the calibrated smooth fixture require p95 **within the selected reader's predicted p95**, with static sparkle RMS ≤**.0001 Y**. See the Stage 2 record for the ceiling correction.
- **Fallback confirmed:** neither an EMA of each stored probe nor a cubic that is bypassed can fix a discontinuous **address selection**. Replace the all-rejected branch (`G:874–878`) with **receiver-side spatial support**: use current open native-cell display incident/sector values on the connected side of the wall, normalized interpolation along that strip; do not blend the remote wall side or invent same-side values from a mixed block average. If needed, supply those values to the *reader publication*. Along the simulated one-cell strip a same-side native linear control achieves **.000568** p95 Y error (`artifact_model.txt:21`), conditional on having native observations. Gate: reduce the .04496 fixture jump below **.005 Y**, continuous same-side variation, no increase of cross-wall light relative to the old dark side. Re-test toggling and digging.
- **Stepped native reference:** no reader can reconstruct missing visibility uniquely. Compare a reader-only higher-spatial-resolution visibility reference to the original native profiles before proposing publication changes; do not modify accepted transport or mislabel smoothing as recovered detail. For every reader trial require unchanged feedback, cold usability and four-attempt warm toggle on the frozen-input fixture (`angular.txt:22–24`).

**Capture discriminator:** P3 should reproduce zero off-grid RGB edges in the unmasked ROIs. At P1 require changes **off** the old mod-3 grid and at least **50% lower** p95 vertical neighbour change in the main ROI (target ≤.00209 Y with matched contrast); report the coarse-knot metric independently at the same physical offsets. This is a proposed A/B threshold, not a result from an unrecorded P1 frame.

## P1, bloom off: reader and display-format decision (`175919`)

**Prototype C + a six-lookup, luminance-bounded cubic approximation on background DC. Keep terrain’s four masked taps, the eight-sector fit and the existing feedback record.** The coarse lines in this gap are primarily changes of slope at the *background* probe spacing. Spending 16 full-CH decodes per terrain pixel targets the wrong receiver. C spends four bytes more per probe than the minimum-stride B to make the DC filterable and store its luminance bound. This is a selection for an A/B, **not a qualified production change**: the quality comparison is an offline substitution, and only isolated reader costs have candidate timestamps.

### What the new image establishes

Only `ppr-2026-11-25-175919-ppr_frontier-lighting_lab-s42.png` was used here (SHA-256 `cade8cee2e9652bdc806c44e52b906d51b346e012a395b44c50cad18fe1986d7`). 1280×720; seed 42; lower-left camera origin (35.087, 26.986) m, half-height 7.880 m. Native pitch **15.228 px**, probe pitch **30.457 px**. The fixed lab shells project to x=315–346 and 711–742 with tops at y=246.8 (`game/colony/WorldGen.LightingLab.cpp`). The [lossless crop](../evidence/2026-11-26-ch-temporal-model/p1-gap.png) is x=[360,690), y=[185,515), *between* the walls. No popup pixels. Linearize sRGB first, then use Rec.709 Y and average 24-pixel-wide strips. All coordinates below refer to the original image.

| At x=424:448, knee y | Spacing px / native cells | Slope above → below (Y/native cell) | `D²₆Y` | Fitted value gap Y |
|---:|---:|---:|---:|---:|
|236|—|0 → −.02214|−.005224|+.003637|
|271|35 / 2.30|−.02298 → −.04337|−.005748|−.001208|
|299|28 / 1.84|−.04530 → −.01751|+.009816|−.001658|
|331|32 / 2.10|−.01742 → −.00487|+.003656|+.000927|
|359|28 / 1.84|−.00508 → −.00241|+.000917|−.000070|

`D²ₕY = Y(y−h)+Y(y+h)−2Y(y)`: half the listed difference is the signed displacement from a chord, up to **.00491 Y** here and **.00578 Y** at x=392:416, y=299. Slope/intercept fits use offsets 3–10 px on each side; the intercept gap extrapolates both fits and is not an observed single-pixel jump. Across four strips the independently fitted linear-knot pitch is **30.0–30.5 px** (1.97–2.00 cells). A constant-per-interval model with its own phase/levels/pitch gives withheld-row RMSE **.00807–.01189 Y**, versus **.000172–.000356** for continuous piecewise linear. There are weaker roughly one-cell intervals, e.g. y=238,256,270 at x=392; not every peak is a two-cell knot.

At x=436 the *unshifted* probe centres are y=231.6,262.0,292.5,322.9,353.4,383.8; containing-block boundaries are another 15.23 px away. Apply the actual per-layer receiver offset from `assets/shaders/grid_background.slang:120–134`, with the Lighting Lab stack’s .08–.70 parallax: the six predicted centre ranges are **234.7–241.2, 265.1–271.4, 295.4–301.5, 325.8–331.5, 356.1–361.5, 386.4–391.5**. The first five contain independently detected knees at x=424:448; the sixth is weak there but visible farther right. This registration, open geometry and nonzero interior slopes favour `angularMean` (`world_lighting_ch.slang:162–185`), not terrain’s all-rejected fallback. The composited SDR image does not reveal a receiver ID or unique unshaded probe values.

### Reader comparison at equal spatial publication

The first error column below uses a smooth sloping logistic penumbra whose width increases away from the pillar; fitted floor .01948 Y, contrast .19670, data fit RMSE .00405 Y. Sample its four native cell centres per probe, then compare to its known continuous function. The second column repeats the earlier periodic oblique-wave fixture in its original units. For the photo columns, independently fit a bilinear lattice from every third row/column (held-out interior RMSE .000569 Y; fitted y pitch 30.0, weakly constrained x pitch 27.25). Add **candidate reconstruction minus fitted bilinear** to the original pixels, preserving the unexplained residual. This is a sensitivity test on the composite, not four recovered layer fields, a new capture, or proof of what a live shader will remove.

| Reader | Fitted p95 error Y | Smooth p95 error | Coarse knee p95 Y at h=6 (reduction) | h=3 reduction | GPU lookups per DC evaluation |
|---|---:|---:|---:|---:|---|
| Current bilinear | .004450 | .23444 | .002144 (baseline) | — | 4 record DC words |
| Hermite weights | .006704 | .23380 | .002300 (**−7%**) | −9% | same 4 |
| Bounded separable Catmull–Rom | .001976 | .12359 | .000766 (**64%**) | 15% | 16 points |
| Vertical cubic, horizontal linear | .002164 | .19687 | .000757 (65%) | 15% | 3 filtered, no clamp |
| Five filtered + three central RGB gathers | .001993 | .12542 | .000777 (64%) | 15% | 8 instructions |
| **Five filtered + one central Y gather (C)** | **.001993** | **.12536** | **.000777 (64%)** | **15%** | **6 instructions** |

Knee score = p95 `|(D²ₕY − D²₃ₕY/9)/2|` on 34 blind detections, suppressing locally constant curvature. It measures linear Y, not percentage contrast. At half-pitch offsets the h=6 score changes **.000630 → .000252** for C; across *all* rows **.001233 → .000627**. Hermite gives **.002679** across all rows: imposing zero derivative at every knot makes terraces. At h=2, C is slightly *worse* (.000639 vs .000600); the result is a coarse-band improvement, not removal of all fine variation. [Visual substitution](../evidence/2026-11-26-ch-temporal-model/p1-comparison.png) shows only the scored interior modified; [raw lines, spans and fits](../evidence/2026-11-26-ch-temporal-model/p1_readers.txt).

**Reader arithmetic.** Bilinear is three RGB lerps or four weighted accumulations after unpack. Hermite substitutes `f*f*(3−2*f)` per axis (`docs/oni_v22.slang`, `Sampling::Bilinear::hermite`): two multiplies and a multiply-add per axis. Full cubic generates four polynomial weights per axis, sixteen weighted RGB accumulations plus central min/max/clamp; per-component bounds. The cheaper cross combines the two positive middle weights per axis into a hardware-linear position, using one central lookup and four side lookups; omits products between the small outer lobes in x and y. It preserves constants; before limiting, axial data get the full 1D cubic. See `weights`/`read` in `p1_readers.py` and `MODE==8` in `p1_gpu.py` for exact coefficients. C uses two scalar divisions for the merged coordinates, five weighted RGB terms, one gather of the four central stored Y values, min/max, a luminance dot and one rescale. Clamp RGB nonnegative first, limit Y to the central range padded for half rounding (`±0.05%` plus `3e−8`), preserving hue when Y>0. This bounds **luminance**, not every colour component. Use level zero, clamped texel addressing and texel-centre UVs. The three-filter vertical control saves more time but loses much more oblique detail.

### Display ABI: buy filtering, not extra directional bits

For 512² probes (262,144), sizes below are logical payloads; MiB = 2²⁰ bytes. DC word throughout A/B is RGB9E5 (RGB mantissas bits 0:8, 9:17, 18:26; E 27:31). AC order is cos1.rgb, sin1.rgb, cos2.rgb, sin2.rgb, cos3.rgb, sin3.rgb, signed two’s complement, least-significant byte first; m4 implicitly zero. Let M be the maximum of the 18 absolute AC components. Round signed codes nearest-even to symmetric endpoints; never emit −128/−32768. Zero AC emits zero step/codes. Little-endian fields, explicit word extraction, no `float3`/SIMD struct packing.

| Display format | Exact storage and alignment | MiB field / display pair | Full bytes/tap / 4 taps | Why |
|---|---|---:|---:|---|
| Existing | 32 B, 4-aligned: DC, FP32 step, 24 int8 (last six zero for HRC) | 8 / 16 | 32 / 128 | Feedback ABI stays exactly this |
| A | 32 B, 4-aligned: DC @0, FP32 **M** @4; 6×int16 @8 (step M/32767), 12×int8 @20 (M/127) | 8 / 16 | 32 / 128 | Best first-order precision, no bandwidth saving |
| B | 24 B, 4-aligned, six words: DC @0, 18×int8 @4–21, BF16 step @22–23 | 6 / 12 | 24 / 96 | Smallest interleaved option; DC still manually decoded |
| **C** | **Two resources**: RGBA16F texel (8 B: decoded RGB9E5 C0 in RGB, dot(C0, Rec.709) in A); five 4-aligned words (20 B: 18×int8 @0–17, BF16 step @18–19) | **2+5 / 14** | **8+20 / 112** | Direct filtered DC and one-instruction Y gather; no extra dispatch |

B/C step = BF16 nearest-even of `float32(M/127)`; quantize with the **stored** step; decode by shifting its 16 bits into FP32’s high half. This retains FP32’s exponent range with ~0.39% maximum relative rounding for normal scales; extreme underflow to zero encodes zero AC. C is **28 logical bytes/probe, not a 28-byte structured buffer**: no per-probe padding or host texture-row-pitch assumption. Every valid decoded RGB9E5 channel is exactly representable in half, including the smallest nonzero step 2⁻²⁴ and largest value 65408. Round only the auxiliary luminance to half. Preserve existing invalid/nonfinite/DC-range handling at publication.

DC-only current/A/B need only 4 useful bytes per point, 16 B per bilinear lookup (64 B for point cubic), independently of record stride and actual cache lines. For C one point texel is 8 B; five bilinear lookups are **not** five texels. Ideal texel-centred cross uses 4 central + 8 side texels, with the alpha gather reusing the four central; hardware can fetch more, up to four texels per filtered instruction. These are logical footprints, not measured DRAM transactions. Full CH cubic would address 512/384/448 B for A/B/C, respectively, before mask work. Keep `fineTapWeight`, renormalization and containing fallback untouched; no 16-probe mask scan.

**Quantization alone.** [Byte round trips and raw results](../evidence/2026-11-26-ch-temporal-model/p1_formats.txt): 96 oriented signed eight-sector lobes plus copies with weak m1, 256 directions, RGB RMS error per diffuse irradiance order against its own float projection (gain π/(1+m²), basis normalization included, prior to material contrast). Separately modulate signed orientations and amplitudes over the pose envelope, apply a fixed diffuse direction and reconstruct with the four-tap terrain reader. Last column is its p95 absolute pixel error, not a prediction of terrain pixels in the photo.

| Format | DC RMS | m1 RMS | m2 RMS | m3 RMS | Directional p95 Y |
|---|---:|---:|---:|---:|---:|
| Current | .0015190 | .0010880 | .0004138 | .0002132 | .0002180 |
| A | .0015190 | **.0000042** | .0004138 | .0002132 | .0001629 |
| B | .0015190 | .0011103 | .0004320 | .0002086 | .0001925 |
| C | .0015190 | .0011103 | .0004320 | .0002086 | .0001925 |

At fixed six-lookup reader the DC-only photo substitution scores **.0007792 Y for all four** after DC quantization; p95 change in signed knees between formats is zero. On the directional fixture C’s p95 quantization-only chord by order is .00002135/.00001584/.00000968/.00000324 Y. A cuts the m1 contribution to .000000057 but cannot fix a DC interpolation artifact. B and C have identical AC precision. HRC angular bandwidth, fitted orders and publication cadence do not change.

### Cost and qualification

One accepted bridge currently writes 8 MiB feedback + 8 MiB display; A/B/C would write **16/14/15 MiB total**, respectively, in the existing dispatch. With both ping-pongs resident, feedback+display is **32/28/30 MiB** (current 32). C’s bridge has two display stores, one DC unpack/luminance dot/half conversion and BF16 step packing; an extra image binding and image UAV→sample transition. No history read, new pass, sector fetch or full-resolution publication. Allocation granularity, image tiling, descriptor cost and extra store latency are not priced by subtracting logical bytes.

The [RTX 2080 raw GPU results](../evidence/2026-11-26-ch-temporal-model/p1_gpu.txt) time warm 1280×720 draws, GL 4.6, driver 620.73.04, one DC evaluation or four shifted ones per pixel. Sixteen randomized paired blocks after warm-up, 12 draws per GPU elapsed query. Four-layer paired median deltas vs four manual bilinear evaluations: **Hermite +.000044 ms, bounded 16-point +.20504 ms, five + three gathers +.02384 ms, vertical three −.04247 ms, C six −.00291 ms**. C measures .07949 vs .08241 ms. This is the cheaper cubic-like reader demonstrated at the relevant *layer count*. Isolated unmasked four-tap directional test: old .10722, C .07219 ms (paired **−.03501 ms per full screen**). It evaluates a simplified in-plane diffuse transfer per tap, unlike PPR’s interpolate-then-material path; no sinks, textures for appearance, MSAA, early exits or scene scheduling. These timings are not additive whole-pass savings.

**Current Vulkan baseline at the sidecar pose:** `clang-rel`, RTX 2080, P1, bloom off, seed 42, 1280×720. Readiness verified origin (35.087002,26.986000), pitch .021888889 m/px at overview setup, manual EV0, sky12, spatial MSAA on. Frozen tick 0; matched camera and rendering settings, **not a replay of the exact simulation tick/UI/lighting state** in the screenshot. GPU median **`Grid.Terrain.Opaque + Grid.Terrain.Translucent` .065666 ms** (IQR .065010–.066258, 11 frames with both ordered labels inside the scene submission). Whole submitted GPU work **6.825151 ms** (IQR 6.734519–7.352335, 292 complete three-submit frames). More frames than valid terrain pairs: missing/degenerate label intervals were not treated as zero. Separately, valid `Grid.Background` and `Grid.Background.Bake` intervals had medians .201505 ms (53) and .063073 ms (292); do not add marginal medians to estimate a frame. Include both paths in an A/B: `fragmentBackgroundSpatial` shades per admitted MSAA sample; the single-sample optical bake can also run. [Timing rows and replay instructions](../evidence/2026-11-26-ch-temporal-model/README.md#p1-bloom-off).

**Prediction for A/B:** no tap growth on terrain; directional unpack/accumulate shrinks nine RGB terms to seven, offset by a second resource per tap. Background’s four-layer reader has only ~.003 ms/full-screen measured headroom (independent repeat **−.00284 ms**); budget its incremental cost as approximately neutral, *not* as the −.205 ms difference against the unshipped cubic. Expect a small nonpositive delta **if** real coverage/cache behaviour and bridge stores preserve the isolated savings. For planning, carry terrain at the measured **.066 ms (Δ 0 ms)** and the total at **Δ 0 ms** until a paired trace replaces those estimates. No positive headroom is available by policy. Do not multiply the whole terrain pass by the isolated kernel speed ratio.

### Migration and acceptance

1. Add a display-only host/Slang codec and explicit stride/offset assertions next to `PackedCH` (`App.Renderer.WorldLighting.cppm:30–64`, companion `.cpp:156–217`, `assets/shaders/world_lighting_codec.slang`). Separate display byte constants and texture descriptor from `kFineCHBytes`. Require sample/filter/gather + typed storage support for RGBA16F on the target; include host/device round trips, zero/negative AC, extrema, tiny scales, invalid DC and exact decoded RGB9E5 tests.
2. In `hrcBridgeCH` (`world_lighting_hrc.slang:823–861`), retain the original packed feedback for its dedicated output and feedback-only path; encode display from the same all-open projection (reuse it), all-sink DC or mixed projection as appropriate. Update `App.Renderer.WorldLightingPass.cppm` and `App.Renderer.WorldLightingPass.Transport.cpp` allocation, clear, binding, acceptance swap, readable states and teardown: texture and AC candidate publish **together** or neither does. Split the ledger’s two same-size assumptions at `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp:1945–1946`; query **device-required image and buffer** bytes for each ping-pong, keep feedback’s 32-B stride. Audit test uploads, reflection, grid bindings and diagnostic views that currently take one `g_fine_ch` buffer.
3. `grid_background.slang` keeps its layer shifts, material colour/alpha and world clamp; replace only `angularMean`’s reconstruction. `grid_tiles.slang:825–883` uses C at the same four points for terrain and particles, unchanged sink logic and existing material transfer. Use seven stored coefficients, implicit zero pair wherever a nine-coefficient API is required. No sector, cascade, feedback-source, temporal or inverse-lighting change.
4. **Ship gates (all required).** Freeze matched 175919 settings/pose, record accepted field, native/pre-post linear values, receiver ID and actual layer sample coordinates. On registered pixels require ≥50% lower h=6 p95 (≤.001072 Y at this baseline), ≥10% lower h=3, lower all-row h=6, no worse smooth-reference p95; fitted and periodic regression ceilings **.0021 Y / .130**. Check high-chroma edges for halos, nonnegative colour, no new light on the dark side of seal/strip fixtures; pan/stop through probe boundaries and require no new visible seams or history trail. Static repeat RMS ≤.0001 Y; first accepted cold frame usable; warm toggle settles in ≤4 accepted attempts. Demand byte-identical accepted feedback and transport outputs across cold/warm/dig/reject/hold; failed/held publication must expose neither half of a candidate.
5. Interleave whole-engine Vulkan A/B runs at the pose on the same GPU/clocks; timestamp **bridge, background, both terrain labels, particles, and total submitted GPU frame**. Use paired run medians and p95, enough repeats for the upper confidence bound on **net frame delta ≤0.000 ms**, including cold/active-publication workloads, no hidden new pass. Repeat on supported backends before rollout. A positive or inconclusive frame result does **not** pass. **Invalidating risk:** the composite’s fitted slope breaks may already be present in native incident light rather than introduced by background DC reconstruction. If registered native/receiver evidence shows that, withhold this reader/ABI migration as the banding fix.

Reproduce the image and format tables from the bundled crop (Python 3, NumPy, Pillow); the optional last command requires a real GL context, GLFW, and PyOpenGL. Timing varies with device clocks; the numerical fixtures are deterministic.

```sh
cd docs/superpowers/evidence/2026-11-26-ch-temporal-model
OPENBLAS_NUM_THREADS=1 python3 -B p1_readers.py   # optional argument: original 175919 PNG to regenerate crop
OPENBLAS_NUM_THREADS=1 python3 -B p1_formats.py
python3 -B p1_gpu.py
```

### Format C implementation trial (bilinear retained)

The Stage 1 candidate separates the display DC texture (RGBA16F) from the
20-byte AC buffer and publishes both with the existing feedback acceptance
index. Feedback still writes `PackedCH` (32 B). The eight-sector fit,
dense-cell gather, transmissive scatter and transport are unchanged. Terrain
and particles retain the four masked taps; background keeps manual bilinear
weights over four decoded DC texels. The inspection views use the same
published pair.

Using the configured Slang compiler, all 11 non-bridge HRC entry points
matched the baseline SPIR-V after stripping debug information, compacting IDs
and normalizing reflection-assigned binding numbers. This verifies transport
shader code, not a byte comparison of captured feedback over a live toggle.

| Resource / operation | Previous logical payload | Format C logical payload |
|---|---:|---:|
| Feedback ping-pong | 16 MiB | 16 MiB |
| Display ping-pong | 16 MiB | 4 MiB DC + 10 MiB AC |
| Bridge stores per attempt, display + feedback | 16 MiB | 15 MiB |
| Four full CH taps | 128 B | 112 B |
| Four DC-only taps | 16 useful B (DC words) | 32 B (RGBA16F texels) |

These are payloads, not measured memory traffic. On this Vulkan device the
descriptor ledger reported 8,388,608 B per feedback buffer, 5,242,880 B per
display AC buffer and 2,097,152 B per DC image, all at 1,024 B alignment.
Device-required bytes matched the logical sizes for these six descriptors.

Three interleaved Release Vulkan pairs on RTX 2080 / 620.73.04 used the fixed
sidecar pose, frozen tick 0, P1, bloom off, sky hour 8, EV0 manual and
Performance closed. The old sky-hour-12 Vulkan timing and isolated GL reader
timing above remain reference context, not samples in this A/B. A focused
bridge test found the Vulkan image store could truncate the luminance
channel by one half-float code. The candidate now applies the existing
nearest-even half codec explicitly to alpha; RGB read back exactly without
that conversion. The bridge test passed after this correction. The table
below uses only the fresh pairs collected with the corrected candidate
(`05`–`07`); the first cohort (`02`–`04`) is retained separately.

| GPU interval | Baseline median of run medians (ms) | Format C median of run medians (ms) | Paired deltas (ms) |
|---|---:|---:|---:|
| Terrain (same-frame opaque + translucent) | .065859 | .063315 | −.001841, −.002928, −.002320 |
| Background | .202612 | .166819 | −.032962, −.035793, −.035361 |
| Background bake | .063362 | .054082 | −.008800, −.009280, −.009344 |
| HRC bridge | .355191 | .358311 | +.003744, +.002336, +.003743 |
| Particles: solid/liquid | .035138 | .027665 | −.007041, −.007472, −.007329 |
| Particles: gas | .016993 | .016930 | +.000160, −.000063, +.000033 |
| Particles: surface composite | .035057 | .027649 | −.007104, −.007408, −.007280 |
| Submitted frame | 7.247550 | 6.772609 | −.529531, −.551443, +.051195 |
| Submitted frame p95 (per run) | 7.643097 | 7.508341 | −.510223, −.134756, −.066070 |

Frame IQR widths were .655–.785 ms across the six runs. The median comparison
is **inconclusive** for the no-growth requirement despite lower p95 in all
three of these pairs. The bridge was slightly slower in all three.

At the original 34 sites, subtracting the same fitted smooth reference from all
six sRGB-decoded crops gives a median run h=6 knee p95 of **.002638 →
.002639 Y**. The h=3 result is `.00114395 → .00115063 Y`; Stage 1 is not a
knee treatment. The gap crops were not bit-identical: in the paired A/B
captures, 2.10–9.20% of pixels changed by at most one 8-bit code per channel.
Between baseline repeats, 2.80–10.22% of pixels also changed by at most one
code. That is not a linear/pre-post RGB9E5-step bound. The full shaded-image
gate has not been established.

Captures, reproduction sidecars and raw measurement paths are indexed in the
[evidence record](../evidence/2026-11-26-ch-temporal-model/README.md#format-c-trial).
`clang-dev` and `clang-rel` both built; Dev routine passed 58/58, including
the reader, codec, projection, settlement and scalar entries. Format fix,
format check and semantic style passed; the changed Vulkan entry points
passed `spirv-val`.

Stage 1 accepted by coordinator: the unchanged knee is expected with the
bilinear reader. Differences of at most one SDR RGB code in the scored gap,
also present between baseline repeats, are within capture/quantization noise.
The linear RGB9E5-step bound remains unverified. The paired data show no
evidence of growth overall, but do not resolve a whole-frame no-growth claim.
Native incident-light attribution and DXIL/D3D12 remain unverified. The
background cubic is evaluated separately below.

### Stage 2: accepted background-only cubic

Compared to the accepted Stage 1 (`538787f7`), only the background DC reader
changes. It samples five explicit level-zero RGB positions through the
existing linear clamp-to-edge sampler and gathers four central alpha values
from the single-mip texture. It clamps nonnegative RGB, applies the padded
luminance interval and rescales RGB together. `spirv-val` passed, and the
direct shader probe's SPIR-V has exactly five sample instructions plus one
alpha gather. Terrain, gas, inspection, CH publication, feedback and transport
are untouched.

The three matched frozen Vulkan pairs (`08`–`10`) reduce the reference-subtracted
h=6 p95 at the 34 original sites from **.00263818 to .00097923 Y (62.88%)**,
passing the 25% gate and close to the 64% prediction. The paired reductions
are 59.78%, 62.89% and 63.56%. At h=3, p95 rises from .00115053 to .00118598 Y.
Fixed lit/shaded strip means change from .329207/.050429 to .332153/.049890 Y;
the measured shadow contrast does not flatten (.278778 → .282261 Y).

The calibrated smooth fixture ran the production reader on Vulkan at 34,081
sample positions with the original fitted continuous shadow and lattice phase.
Its p95 error improved from .00437021 to **.00193533 Y** (56%), within the
selected five-filter-plus-alpha-gather reader's predicted **.001993 Y**.
The coordinator corrected the earlier **.0015 Y** ceiling because it was
below the adopted model's own prediction; no coefficients changed.
The repeat-dispatch RMS was **.00000000 Y**, within the .0001 Y static fixture
gate; this is not a temporal measurement of the whole rendered scene.

| GPU interval | Stage 1 median of run medians (ms) | Stage 2 median of run medians (ms) | Paired deltas (ms) |
|---|---:|---:|---:|
| Background | .167297 | .190849 | +.024432, +.023551, +.025088 |
| Background bake | .054641 | .060834 | +.006497, +.006047, +.006448 |
| Terrain (same-frame opaque + translucent) | .063891 | .063714 | +.001824, −.003264, +.000080 |
| HRC bridge | .358786 | .359523 | +.000737, −.001727, +.003040 |
| Submitted frame | 8.428258 | 8.961383 | +1.036452, +.237222, +.046911 |
| Submitted frame p95 (per run) | 12.913461 | 13.953700 | +1.559926, +1.263323, −.486396 |

| GPU interval (median) | Pre-Format-C | Stage 1 | Stage 2 | Net vs pre-Format-C |
|---|---:|---:|---:|---:|
| Background | .20261 ms | .16730 ms | .19085 ms | −5.8% |
| Terrain | .06586 ms | .06389 ms | .06371 ms | −3.3% |
| Submitted frame | 7.24755 ms | 8.428 ms | 8.961 ms | Inconclusive (2.510–3.475 ms IQR in the Stage 2 pairs) |

The chain reports medians from two A/B cohorts, not a direct pre-Format-C
versus Stage 2 pair. In the second cohort, the background pass and bake
consistently cost more. The background reader's +.0235 ms cost stayed within
the headroom gained from Format C; the combined measurements are lower for
both background and terrain. Whole-frame medians trend upward in the Stage 2
pairs, but the no-growth claim is inconclusive at the observed noise.

The matched captures isolate a background-reader contribution to the visible
coarse knees. They do not establish whether the native incident field already
contains the same breaks. The background-reader change reduces the coarse
knees by 63%, and no result attributes the residual to terrain. Stage 3 is
not needed; terrain keeps its four masked taps.

**Decision:** accept Stage 2 without tuning the prescribed reader. It passes
the pose knee, corrected smooth-fixture and static fixture checks. Publication
code is unchanged; linear RGB9E5-step image equality, native incident-light
attribution, a live four-attempt warm toggle, before/after feedback-byte
equivalence, and DXIL/D3D12 remain unverified.

Both Stage 2 builds, format/style, Vulkan SPIR-V, focused material/codec/scalar
CTest entries (3/3), and the explicit cold-start leaf passed. The full routine
(58/58) and GPU-validation (15/15) runs cover the accepted Stage 1; they were
not repeated for Stage 2.

[Stage 2 captures, sidecars and raw summaries](../evidence/2026-11-26-ch-temporal-model/README.md#stage-2-background-reader-trial).
