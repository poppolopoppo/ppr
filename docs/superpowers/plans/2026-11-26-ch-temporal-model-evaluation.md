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

## Opaque-pillar quads

**The opaque faces need a different fix from the background.** The eight seals show a two-cell lattice *inside solid terrain*: the brightness changes within each quad, but its slope changes sharply at the probe centres. Those pixels interpolate four fully dense display probes. Each probe contains the average of four native face-incident values in DC and zero AC. Neither a mixed-probe branch nor the current draw octants are needed to produce the interior pattern. The strongest upstream candidate is the switch between *which open side lights a buried cell*, followed by 2×2 averaging and bilinear terrain reconstruction. The PNGs identify the display path and its lattice much more securely than they identify the individual native fill values.

**Disposition after native readback:** correct the existing native display
incident fill and keep the 2×2 publication into Format C. The NW seal’s native
luminance dropped **.392107 → .056959** when its seed switched from south to
west. The median adjacent step was **.258849** across seed-side switches vs
**.001379** on the same side. All 16 wholly dense probes had zero AC; each DC
matched the native 2×2 average within **.000526 per RGB channel**. The bridge
faithfully publishes a discontinuity already present in its input. No second
display field or native-resolution terrain reconstruction is planned.

### Registration and measurements

Code references in this section are to **`24b90132`**, before the parallel octant-filter change. Two input corrections matter for reproduction:

- Both PNGs are 1280×720. The Debug widgets show pixel scale **2**, 4× MSAA upsampling checked, sky hour **8**, and **Bloom checked**. The sidecars do not record these switches. The scene confirms P2: zero RGB mismatches within horizontal or vertical 2-pixel pairs in the NW face and inter-basin crops. We measure one observation per 2×2 display block and exclude UI, including the tooltip. Treat these as the supplied stills, **not** as verified P1/bloom-off results.
- `WorldGen.LightingLab.cpp:111–124,474–490` fills **eight solid 9×9 `lab_seal` squares** on the outer ring; the **eight separate 5×5 glass squares** have different inner-ring centres. There is no glass core to mask out of an outer face. `lab_seal` is opaque, flat-normal, white-textured and non-emissive (`assets/worldgen/default/materials/asset-material_lab_seal.toml`). This is a useful controlled receiver.

World coordinates follow the lower-left viewport origin. For half-height `h`, one native cell spans `S=720/(2h)/3` display pixels. For the room, `S=10.208`, so a face spans **91.87 px** and a probe **20.42 px**. Since all eight lower-left cell coordinates are even, the four fully dense probe centres are **1, 3, 5, 7 cells from the west/south face edges**, not 0, 2, 4, 6. In `[1,7]²` all four bilinear taps are dense. The north/east partial row/column of containing blocks is outside this test. A 9×9 face covers 16 fully dense and 9 partial 2×2 blocks. A rim *interpolation stencil* may also reach entirely open blocks.

[Annotated faces: original and intervention](../evidence/2026-11-26-ch-temporal-model/opaque-faces.png) · [lossless source tiles](../evidence/2026-11-26-ch-temporal-model/opaque-rois.png) · [raw measurements](../evidence/2026-11-26-ch-temporal-model/opaque_quads.txt). Yellow ticks mark predicted centres; rows alternate original and substitution. The substitution changes luminance at fixed chromaticity, not the silhouette.

| Seal (world centre) | Fitted pitch x/y, display px | Fitted first-centre offset x/y from predicted, px¹ | Within-quad Y span² | Interior knee before → simulated | Whole-face knee before → simulated³ |
|---|---:|---:|---:|---:|---:|
| W (876,568) | 20.67 / 19.90 | −2.04 / +2.04 | .0906 | .01263 → .00560 | .01694 → .00927 |
| SW (884,548) | 20.16 / 20.16 | −1.02 / +1.02 | .1591 | .01599 → .00576 | .01512 → .00875 |
| S (904,540) | 19.14 / 20.16 | +1.53 / +1.02 | .1106 | .01505 → .00576 | .01711 → .00698 |
| SE (924,548) | 20.42 / 20.67 | 0 / −.51 | .1398 | .01447 → .00758 | .01654 → .01648 |
| E (932,568) | 20.42 / 20.16 | −.51 / +1.53 | .0672 | .00659 → .00301 | .02713 → .01988 |
| NE (924,588) | 20.42 / 20.67 | 0 / +1.53 | .1312 | .01296 → .00837 | .02165 → .01402 |
| N (904,596) | 19.90 / 20.42 | 0 / +1.53 | .0625 | .01111 → .00641 | .03883 → .00699 |
| NW (884,588) | 20.42 / 20.67 | −2.04 / +1.53 | .1696 | .01558 → .00887 | .01938 → .00897 |

¹ Separate one-dimensional fits along each axis, with independent slopes for each transverse profile, free pitch 1.55–2.50 cells, free phase ±½ cell and withheld P2 rows/columns. Signs refer to increasing **world** coordinates. Observed pitch **1.88–2.03 cells**; phase is within about one P2 sample. For example, the NW square projects to x=305.3–397.2, y=129.6–221.4. Predicted interior x knots are 315.5, 335.9, 356.4, 376.8. This registers to world probes, not just to identical square sprites.

² Inverse-sRGB Rec.709 Y, median of the nine inner tiles’ `p95−p05` ranges. A constant-quad model with the actual containing-address phase has withheld-pixel RMSE **.0179–.0421 Y** across seals; continuous bilinear fit at the *fixed* odd centres has **.00174–.00626**. The within-quad gradient is real, not merely antialiasing at tile edges.

³ Knee = p95 of `|Y(p−4)−2Y(p)+Y(p+4)|/2` along x and y, within 1.1 display px of registered probe lines. Four px samples **either side** of a line detect a local change of slope rather than the intentional broad brightness difference across an entire probe. Core requires both ends to have wholly dense support; whole-face excludes the silhouette and includes the rim. For all cores pooled, the same chord **halfway between** probe lines is only **.00258 Y**, vs **.01428** on the lines. The rim is not universally fixed by changing buried fill.

**`200908`, basin shadow.** At `h=5.838`, the scale here is **20.555 px/cell, 41.110 px/probe**, not the earlier `175919` scale. Projected walls are x=105.6–146.7 and 640.0–681.1, with tops at y=345.5; both silhouettes agree with the image. We tested [between the walls](../evidence/2026-11-26-ch-temporal-model/opaque-shadow.png) **and** [east of the second wall](../evidence/2026-11-26-ch-temporal-model/opaque-east-shadow.png). Cyan marks the strongest local knee in each *predicted* per-layer centre window, not a free detection.

| Open ROI, original display coordinates | Guided spacing min/median/max | Within-interval Y span⁴ | Raw 8-px chord p95 | High-pass knee at centres / off / all rows |
|---|---:|---:|---:|---:|
| Between: 10 strips, x=172…604 | 32 / 40 / 48 px | .02324 | .00200 | .001148 / .000473 / .000708 |
| East: 5 strips, x=700…892 | 34 / 40 / 48 px | .01817 | .00290 | .001121 / .000560 / .000760 |

⁴ Median range over 38 px starting from a registered knee. Each strip averages 20 px horizontally; centres scored y=305–530. High-pass = `|(D²₈Y−D²₂₄Y/9)/2|`, cancelling constant curvature. The p95 slope changes are .0156 and .0220 Y/native cell. At x=268:288, unshifted odd centres are y=324.9,366.0,407.2,448.3,489.4; using the actual layer shifts predicts windows 329.1–337.7, 370.0–378.1, 410.8–418.3, 451.6–458.4, 492.3–498.3. Measured y=333,377,409,451,493 (±2 px registration allowance). The first is **12.5 px above the wall top**, not at a containing-block boundary. Independent held-out cubic strip fits, with no layer-phase constraint, prefer 31–42 px in the gap and 37–40 px to the east; constant blocks fit far worse (gap RMSE .00512–.00931 vs cubic .000226–.000332). **This is a weaker, continuously varying shadow; the guided 40-px spacing alone cannot prove a repeat or identify the native source.** The landed reader here is `backgroundProbeMean` (`grid_background.slang:120–135`, `grid_background_probe_dc.slang`).

### Which stage produces the face pattern?

| Hypothesis | Test and verdict |
|---|---|
| **H1: one value per 2×2, then interpolation** | **Yes at publication, no at native generation and no at the pixel.** `hrcDrawSides` writes RGB9E5 incident **per sink cell**. The dense bridge publishes `DC = sum(incident)/(4·Y0)`, AC zero. `sampleFineCH` receives continuous position; `fineTapWeight` returns 1 immediately for a sink, so all four taps survive. The fitted pitch/phase, within-tile ranges and held-out errors support slopes between stored values, not a flat nearest-probe raster. |
| **H2: mixed vs fully dense** | **Can contribute at the rim; cannot explain the interior result.** All taps in the scored core have `open_mask==0`, still giving .01428 Y. Rim-only p95 ranges .01296–.04050 Y before intervention. It includes silhouette/bloom and real lighting curvature too; it is not a numerical estimate of the branch effect alone. |
| **H3: this attempt’s transported octants** | **Not a direct contributor to fully dense display probes.** `base + local.t * transport` goes into the two draw sides. The bridge excludes sink sectors from display; on a wholly dense block no octant is read for the display DC. Filtering those octants with prior feedback held fixed predicts **exactly zero direct change** to these core samples. It can affect open background, mixed probes, or a *later* accepted feedback field, depending on the other lane’s wiring. Do not treat an identity control as a measured A/B of that lane. |
| **H4: buried nearest-side assignment + missing direction** | **Supported upstream mechanism; DC-only storage is established, not in itself enough to cause quads.** Exposed cells take the componentwise maximum over exposed axial faces. A buried cell chooses one nearest open seed (ties by lower linear seed ID), normalizes its offset and evaluates the previous accepted CH’s DC + projected first harmonic. Moving one cell across a side-selection boundary can switch both the incident location and normal. The subsequent box average and bilinear reader turn this into square facets under differently coloured lights. Uniform DC would produce no such pattern. A nearest-side model with just two levels per side, tested by leaving out each recovered dense node, has RMSE .0268–.0866 vs .0640–.1379 spatial SD for constant fill; better on **each** pillar but not a recovery of the true face field. |

Trace: `assets/shaders/world_lighting_hrc.slang:145–208,422–459,660–715,754–816,824–866`; terrain `grid_tiles.slang:819–883,1419–1455`. Prior-face evaluation already **bilinearly** samples the accepted field at the chosen native cell centre; merely adding interpolation to that lookup misses the discrete change of seed/normal. `world_lighting_material.slang` further suppresses AC for a flat head-on normal/view. Do not transfer that observation to normal-mapped P4 receivers.

**Decisive measurement:** freeze one accepted field, read back the registered **9×9 native `display_incident` plus exposure seed/face bits and the corresponding 5×5 `open_mask`/display DC+AC**, and replay the four terrain taps pre-post. Substitute constant incident only on the dense cells while retaining the same octants and previous feedback. A disappearing core pattern with a discontinuity at native seed changes confirms the fill explanation; smooth native values with a remaining large pre-post knee point to publication/reader or an incorrect receiver model. The still alone cannot make this last distinction.

### Counterfactuals on the captured pixels, and what they cost

All rows use the same observed pixels and registered sites. Fit a 6×6 grid including nuisance edge nodes from a subset of pixels. For a substitution, add `new field − modeled old field` to **the original Y**, retaining texture, post effects and unexplained error. No frame is re-lit. Two independent proxies for native inputs: (i) eight fitted side parameters and a nearest-side native assignment, averaged into 16 fully dense nodes; (ii) sample the actual perimeter at native centres as a proxy for exposed open-side lighting, initialize buried cells from the nearest perimeter, **pin the perimeter**, and perform simultaneous four-neighbour averages of buried cells only. For the native override fade from old response at ½ cell from the silhouette to full override at 1¼ cells. The normalized positive cubic B-spline uses native samples on the same seal. This is an absolute DC replacement, not a blur of the displayed screen. The perimeter proxy **does include some mixed lighting and bloom**; the alternate side fit tests sensitivity to that uncertainty.

| Intervention | Address pitch (room) | Dense-core knee p95 | Native-centre chord p95 | All-location chord p95 |
|---|---:|---:|---:|---:|
| Current / filter only current octants, dense-path control | 20.42 px | .01428 | .00369 | .00839 |
| Smooth native incident, re-box to same C: 1 / 4 / 8 pinned sweeps | 20.42 | .00973 / **.00717** / .00753 | .00369 | .00616 / .00485 / .00475 |
| Change only terrain interpolation to bounded Catmull–Rom | 20.42 | .00756 | .00879 | .00873 |
| Publish nearest-side incident at native pitch, bilinear | **10.21** | .00744 | **.03571** | **.02428** |
| Native overlay, 12 sweeps, bilinear | 10.21 | .00700 | .00788 | .00633 |
| **Native overlay, 12 sweeps, positive cubic** | **10.21** | **.00684** | **.00473** | **.00458** |
| Same continuous native reconstruction, independent side-fit proxy | 10.21 | .00716 | .00404 | .00472 |

The recommended row preserves **82–108%** of each core’s original p95−p05 contrast; it does not win by painting each pillar flat. The 4-sweep native cubic boosted SW contrast to **123%**; 24 sweeps barely improved the pooled score. The cheap four-sweep/re-box row halves the core metric, but leaves the north whole-face metric at **.03805** (baseline .03883) and slightly worsens SE. Full-resolution raw nearest-face display moves the artifact rather than removing it. The reader-only cubic improves the nominated lines but slightly **worsens the all-location metric**.

- **Display incident filtering:** incident is already integrated RGB, not eight independently stored display sectors. Smooth it *after* side evaluation, inside the same opaque region, pin exposed cells and material interfaces; do not change `hrcPriorFace` used by transport. A simple four-sweep proof uses four 4-neighbour passes, up to 16 neighbour reads/buried cell, a 4 MiB native RGB9E5 scratch if ping-ponging with the existing display buffer (extra rounding), no added raster taps. Or fuse a halo tile in one dispatch. Re-boxed C is still 7 MiB/field; on shared DC this option can also alter a nearby background sample, which must be checked.
- **Raise all display probes to 1024²:** 28 MiB/Format C field instead of 7; **+42 MiB** for the pair, **+21 MiB** per complete display write and four times as many output probes. Four full terrain taps remain 112 logical bytes, with different cache behaviour; bridge/coordinate/background contracts all change. On wholly dense cells this buys the raw native row above unless the source/reconstruction also changes. The extra AC payload buys nothing on a DC-only seal. Do not raise feedback resolution.

**Shadow is a separate gate.** The terrain-only override has zero direct effect on either open ROI. A strip model with the current axial bounded cubic and a native 5-point cross applied before the 2×2 reduction gives **.001148 → .001117** between walls, **.001121 → .001131** to the east. This is a 1D reduction (locally constant in x), not an engine result for the octant-filter lane. There is no basis for promising that lane removes the shadow either. As an appearance target only, a vertical Gaussian of σ=¼ native cell on the linear observed profile gives **.000415 / .000586**, moving 10–90% penumbra widths by at most **1.76 px**. That includes removal of presentation variation; it is **not** a reason to post-blur the room. Measure the incoming open octants before deciding whether an open-side display filter is also needed.

### Acceptance on these two views

1. **Native continuity and pillars:** target **≤.005 Y** median across the
   former seed-switch pairs without changing the same-side order. At both
   matched frozen poses, target pooled dense knee **≤.0084 Y**, all-interior
   chord near **.0046 Y**, no increase at native centres, and **82–108%** of
   the original face contrast. Preserve exposed-side light and dark-side
   isolation. Report the P1/bloom-off baseline alongside the candidate:
   the P2 counterfactual above is not an engine result.
2. **Shadow:** at the supplied settings require *no increase* relative to **.001148 / .001121 Y** at the same preselected sites for the terrain-only change. For a claim that the **shadow itself** is fixed, require ≥40% reduction in both (**≤.000689 / .000673**), no increase off-grid, ≤2 px change in 10–90% width, no shifted silhouette. Record linear pre-post samples and a second paired **actual P1, bloom-off** capture; do not transfer the P2 thresholds to a different rendering configuration without its baseline.
3. **Engine invariants:** preserve the independent octant filter, feedback
   CH, Format C, background cubic, and P4 anisotropy. Run the transport
   controls, routine 58 and GPU validation 15, and report the native fill
   cost and memory delta separately from whole-frame qualification.

### Native-only relaxation trial

Twelve axial sweeps extended only the pinned faces through same-material dense
cells. Buried values started at zero, not from the old nearest seed. The pass
reused the projection winner-key grid; there was no new lighting allocation or
change to terrain's taps. At accepted attempt 24 all 32 exposed NW seal incident
words and all 100 sampled exposure words matched the baseline. The former
seam step fell from **.335149 to .039658 Y**, and the median at old seed switches
from **.258849 to .026012 Y**. The same-side median increased from **.001379 to
.016127 Y**.

On the matched P1/bloom-off captures, the pooled pillar knee fell from
**.006319 to .003576 Y**, all-interior from **.003150 to .001734 Y**, and the
native-line metric from **.001115 to .000766 Y**. The original P2 still is
not the baseline for these values. Face contrast retention was
**55.83–94.76%**, with seven of eight faces below the target. The candidate
is **not qualified**: the lower slope-break score came with too much
flattening and it missed the native continuity target.

Vulkan Fill medians were **.2453/.2467 ms** (near/far), with IQRs
**.0009/.0012 ms**. The opaque terrain medians were **.0460 → .0453 ms**
and **.0734 → .0714 ms**, with no new tap work. The overall frame cost was
not qualified. Frozen captures, raw native words, score scripts and timing
quartiles are in `out/diagnostics/hrc-native-fill/`.

Replay from the evidence directory with `OPENBLAS_NUM_THREADS=1 python3 -B opaque_quads.py`. Supply `--source <capture-directory>` to regenerate the lossless inputs; both original SHA-256 digests are checked. [Script](../evidence/2026-11-26-ch-temporal-model/opaque_quads.py) and [per-face, per-strip and sensitivity output](../evidence/2026-11-26-ch-temporal-model/opaque_quads.txt).

### Buried fill after the failed contrast gate (`638b691a`, frozen P1)

**Decision: do not promote the 12-sweep fill or substitute a shorter diffusion. No tested extension meets all four gates.** The best non-iterative comparison to carry forward is one-sided continuation with a narrow medial blend: it preserves predicted face contrast and roughly halves the visible probe-line knee, but **fails on the actual NW native inputs**. A different terrain reader cannot correct that failure. This decision supersedes the earlier screenshot-based recommendation to extend a pinned boundary by diffusion.

#### What the failed experiment identifies

The 12 sweeps are Jacobi updates from **zero** on buried cells, not from the old nearest-face light. Pinned nonuniform boundaries converge to a *spatially varying harmonic field*, not one constant rim mean. At 12 sweeps both effects matter: light has not equilibrated from a cold interior, and light from opposite sides is already mixed. The old switch median falls `.258849 → .026012 Y`, but variation appears along the formerly quiet sides (`.001379 → .016127`). The named NW pair falls `.335149 → .039658`. The measured P1 probe/all-interior/native-line p95s improve from `.006319/.003150/.001115` to `.003576/.001734/.000766`; **seven faces lose too much contrast**. Fill alone costs `.245344/.246657 ms` near/far, not a whole-frame delta. These are engine measurements, not estimates from the old P2 photograph.

There is a spatial constraint no sweep count removes. In the readback, the pinned ends of NW column `x=883` are **.392107 and .053957 Y**. At least one of its eight native edges must carry **≥.04227 Y** of change. If the large change is removed from the South–West switch, it must be spread, moved elsewhere, or the definition of the displayed front face must change. This is **not** an impossibility proof for two *median* gates. Rather, a successful model must show *where the change went*. For example, a smooth three-cell-width chord between opposite-side means can score **zero on both native medians**, yet still has **.121094 Y** at the named seam and preserves only **57–100%** contrast. Reporting only the two medians would misleadingly accept its native field.

#### Native replay and frozen-image comparison

[Script](../evidence/2026-11-26-ch-temporal-model/buried.py) · [all parameter rows and per-face scores](../evidence/2026-11-26-ch-temporal-model/buried.txt) · [eight registered faces: before, actual 12 sweeps, medial-blend prediction](../evidence/2026-11-26-ch-temporal-model/buried-comparison.png).

- **Native tests:** use the two attempt-24 dumps `out/diagnostics/hrc-opaque-native/nw-seal-native-and-ch.txt` and `out/diagnostics/hrc-native-fill/nw-seal-native.txt`. Project onto the same axial side using the original seed tie order; round native RGB9E5 after each sweep. Both the old continuation and zero-initialized 12 sweeps replay **81/81 RGB triplets exactly**, including all 32 pinned perimeter samples. Re-boxing/repacking the baseline reproduces **16/16 fully dense DC texels exactly**. Use the same 23 former switch and 61 same-side buried pairs, regardless of the proposed model. All native units below are *incident* linear Rec.709 Y, not displayed Y.
- **Image predictions:** only NW has a native dump. For the other seven seals, estimate the 32 rim values from before/after P1 images. Invert the unclipped part of AgX, fit the registered bilinear lattice, and fit two forward maps (nearest-face and zero/12) to their 16 dense values, with a tangential second-difference penalty. Calibrate the flat seal's linear RGB response on the measured NW probes. Change only the boxed/repacked dense DC; retain the unexplained image residual and original mixed/edge terms. An independent *baseline-only* inverse predicts the SW candidate contrast at **57.0% vs 55.8% measured**; worst error across the eight is about **4 points**. The two-image inverse is a calibration, not an independent validation. Even with true NW native inputs the baseline-anchored model gives `.00434` rather than `.00368` for the candidate's NW knee. Differences near thresholds need an engine A/B.
- **Near is a control, not eight more pillars.** At fixed sites selected in the baseline P1 basin strips, actual h=8 gap/east knees are `.001734/.001636` before and `.001735/.001584` after 12 sweeps. There is no corresponding material shadow improvement to credit to buried fill.

| Extension | NW switch / same-side median | Named seam | P1 pooled probe knee | Contrast retained across 8 |
|---|---:|---:|---:|---:|
| Original, measured | .258849 / .001379 | .335149 | .006319 | 100% |
| Zero start, 12, measured | .026012 / .016127 | .039658 | .003576 | 55.8–94.8% |
| Zero start, 1 | 0 / .000552 | 0 | .003512 | **10.9–66.7%** |
| Zero start, 4 / 8 | .014250 / .016512 ; .028704 / .011310 | .014250 / .033780 | .005317 / .004660 | 31.6–89.5% / 45.2–97.2% |
| Zero start, 12 at half weight | .022164 / .014862 | .025201 | .005144 | 38.1–93.6% |
| Nearest start, 3 | **.003178** / **.035508** | .003178 | .002871 | **84.4–93.2%** |
| Nearest start, 4 / 5 | .095358 / .015681 ; .006277 / .036485 | .124544 / .004050 | .002669 / .002573 | **82.2–91.2%** / **79.3–89.4%** |
| Nearest start, 4 at half weight | .076805 / .033063 | .093019 | .003470 | 89.3–95.3% |
| Two-side distance weighting, gap 0–2 | .056700 / .010720 | .087060 | .003641 | 86.5–104.8% |
| **One-sided continuation, medial gap 1–2** | **.008929 / .007744** | **.059298** | **.003352** | **84.6–101.4%** |
| Broader medial gap 2–3 | .002958 / .011737 | .000635 | .002976 | 76.7–89.9% |
| Only relax old high-contrast switch edges | .004811 / .003573 | .004121 | .003914 | 88.1–98.3% |
| Rescale 12-sweep columns to *pinned ends* | .017830 / .014730 | .084409 | .004283 | 56.4–98.4% |
| Rescale to *old buried-column* statistics instead | .050361 / .023374 | .083118 | .004258 | 91.2–106.5% |

Apart from the two measured rows, the native numbers evaluate the specified computation on decoded NW inputs; the **image** columns are counterfactual. Fewer sweeps **from zero** do not recover contrast: a black centre can win the switch test before the light arrives. Even at 96 sweeps the forecast is only 72–82% (rounded). **From the old seed**, contrast crosses its floor between four and five full sweeps in this forecast; four is marginal given the calibration error. Three sweeps are a stronger image candidate but raise the same-side median **26×**. The alternating three-/four-/five-sweep switch score reflects axial Jacobi parity, not convergence to a faithful continuous face.

For the column controls the gain is `min(4, target_SD / relaxed_SD)` about the target mean; clamp the corrected luminance to the target extrema, preserve RGB chromaticity and re-pin the rim. The first target uses the two exposed ends; the more favourable second uses the old column's seven buried samples. That more expensive oracle repairs *contrast*, not local continuity. Similarly, equalizing only switched neighbours can pass `.005` while leaving a **.167357 Y** maximum at an old switch; the adjacent-pair p95 over the entire seal is **.171158 Y**. Neither is a solution hidden by an overly strict image metric.

#### Selected reference model: continue the exposed side, mix only at the medial axis

For the test square, at buried cell `p` let `r_s` be axial distance in native cells to the exposed rim on side `s`, `F_s` the **pinned RGB at the same tangential coordinate** on that side, and `g_s = r_s − min(r)`. Do **zero iterations**. Set `t_s = clamp(2 − g_s, 0, 1)`, `w_s = t_s²(3−2t_s)`, and publish `RGB9E5(sum(w_s F_s)/sum(w_s))`. Preserve each exposed word exactly. Thus only the nearest side contributes away from ties; sides within one cell of equal distance have equal weight, and competitors have zero weight at distance gap ≥2. **Gap width is a difference of axial distances**, not a two-cell blur radius. At integer native centres the 1–2 transition samples the endpoints; the continuous formula alone does not imply small differences between sampled neighbours. Keep the ordinary 2×2 reduction, Format C and the four terrain taps.

This model predicts **all four gate values**, including the failures:

1. Two-cell slope break: `.006319 → .003352 Y` (47% lower). All-interior/native-line: `.001813/.001056`; anchoring the substitution to the actual candidate instead gives `.003381/.001728/.000768` for probe/all/native. The address pitch remains **20.42 px**; the model reduces its amplitude.
2. Face contrast: W/SW/S/SE/E/NE/N/NW **89.2/96.9/84.6/93.8/92.5/91.6/101.4/95.5%**. Candidate-anchored range **83.4–100.7%**.
3. Same-side median: **.007744 Y**, versus the **.0014** ceiling. Fail.
4. Former-switch median: **.008929 Y**, versus **.005**; named pair **.059298**, worst **.106890**. Fail.

A grid over equal-weight gap 0–3 and fade span ¼–4 cells (¼-cell increments), with falloff 0, .005 or .02 per cell capped at 20% attenuation, tested **624** native variants. **37** passed the switch median; **none** passed the same-side median. The best same-side median among switch passers was **.011737**. This rejects that tested family, not every conceivable front-surface model.

**Cost:** no native overlay, history, raster taps or extra permanent bytes. One display-only pass could read the pinned incident buffer and write buried cells (or use the already loaned scratch). The existing exposure record contains **one** nearest seed, not the competing faces. For this 9×9 fixture, four connected axial scans stopping at the first open cell or the support limit need at most 7 steps/direction, then up to four pinned RGB reads and one packed write per buried cell. A general irregular solid needs an explicit connected-support rule; this square is not evidence that four axes suffice there. Alternatively evaluate the previous accepted CH at each participating open face in the draw: up to 4 CH records/face, 16 total, with no second buffer. The scans/loads are real work. **Neither one-pass variant has a measured ms cost**; dividing `.2453/.2467 ms` by 12 prices one old Jacobi dispatch (~.0205 ms), not a medial gather. With no qualified change, no additional shipping cost is justified.

#### Could a front-face or directional light field avoid the tradeoff?

We can recover part of the *room* field, not just the seal's rim. Each east/north partial block has two sink and two open samples: `(4·Y0·display_C0 − sum(two measured incident RGBs))/2` yields the pair's filtered **open angular mean**. E in order along the edge: **.8553, .8157, .7753, .7355 Y**. N: **.1149, .1139, .1147, .1208**. These are not the prior accepted `C0,m1` values at an individual open cell. There are no W/S open probes in the 5×5 dump. For a sensitivity test only, fill the missing sides from adjacent open-room pixels after inverse AgX, with RGB gains calibrated on E/N. Relative luminance RMSE on those controls is **1.2% E but 68% N**. Parallax, background albedo and mixing matter. Do not treat the missing priors as measured.

| Front/directional trial | Native switch / same median | Named seam | P1 knee | Eight-face contrast |
|---|---:|---:|---:|---:|
| Camera-facing (zero lateral normal), nearest open DC proxy | .507432 / .000367 | .553451 | .010280 | 117–246% |
| Same room DC, blended over gap 0–2 | .104857 / .060540 | .122690 | .006997 | 108–245% |
| Single plane fitted to room DC (no seed switch) | .062227 / .054144 | .052402 | .003677 | 76–198% |
| Exposed CH face return × `max(.8,1−.005r)`, gap 0–2 | .055374 / .010720 | .085838 | .003602 | 86–105% |
| Preserve room DC; decay only directional excess, half-distance 2 cells, gap 0–2 | .082667 / .050686 | .101648 | .006475 | 95–168% |

For the last row evaluate `max(0, μ_s + 2^(−r_s/2)·(F_s−μ_s))` before the blend. `μ_s` is the open DC mean; `F_s` is its oriented face return. This would reuse the same four prior-CH taps for DC and first harmonic, with no second field. Only the full-face-return falloff row is directly testable from the native exposed samples without an estimated `μ_s`. Bounded skin depth also failed: keeping full light for one cell then fading to a common low ambient by depth three gives switch **.004194**, same **.009789**, contrast **68–109%**. The data support neither a free contrast gain from distance falloff nor a unique viewing-direction irradiance from a 2D room field.

**Publication versus reader:** on unchanged medial-blend publication, substituting bounded terrain cubic lowers the estimated probe-line score `.003352 → .002718`, but *raises* the all-interior/native-line scores to `.002149/.002150`. It changes neither native median. Solve the native observable in **display publication** before spending on a reader. Preserve the accepted background cubic, octant filtering, P4 anisotropy and feedback ABI.

**Acceptance and next decision.** Keep the native ceilings **switch median ≤.005 Y; same-side median ≤.0014 Y**, on the same labelled pairs; include the named pair, full distribution, exposed-to-buried edges and maximum so that moving a cliff cannot count as continuity. Preserve all exposed words. Require **82–108% on each individual face**. For matched P1/sky8/bloom-off, use the measured 12-sweep image quality as the proposed target: pooled probe **≤.0036**, all-interior **≤.00175**, native-line **≤.0008 Y**, with no new off-grid or rim seam. The old P2 absolute probe threshold already passes the uncorrected P1 baseline. Confirm thresholds with repeated A/Bs, and preserve near-shadow, cold/warm/reject, feedback identity and zero net frame growth. No new engine build or candidate timing is asserted here.

**One risk that could change the choice:** a camera-facing front surface may see a coherent incident field that **none of the nearest-side data observe**. Capture the prior accepted DC and both signed first-harmonic triplets on **all four open sides**, plus a separately lit, flat camera-facing reference at the same location in a controlled fixture. Compare its continuous front irradiance to the observed contrast *before* changing representation. That missing observation could rescue a front-face model; it cannot erase the measured same-side failure of the tested rim-only blend.

Reproduce from the checkout with `OPENBLAS_NUM_THREADS=1 python3 -B docs/superpowers/evidence/2026-11-26-ch-temporal-model/buried.py`. The script accepts `--diag` for a copy of `out/diagnostics/`; it reads the original NW dumps and the `after-{near,far}/frozen.png` pairs in `hrc-sector-filter` and `hrc-native-fill`, without modifying them.

### Jittering the probe publication on the opaque pillars (`ac96c207`)

**Verdict: the shifted footprint gives a real spatial improvement, but accumulating it over time buys nothing for the static face.** At history weight `.75`, the predicted P1 probe-line knee falls 19%, `.006319 → .005133 Y`, and all eight faces retain contrast. Applying the same mean footprint **once per attempt** gives `.005134 Y`, no sparkle and no history lag. Changing only the four weights *inside* the original block has essentially no mean benefit. None repairs the native seed switch.

[Four-phase visual comparison](../evidence/2026-11-26-ch-temporal-model/probe-jitter.png) (lossless animated PNG, 200 ms/phase for inspection; only the registered core is replaced) · [scores by phase and face](../evidence/2026-11-26-ch-temporal-model/probe-jitter.txt) · [replay script](../evidence/2026-11-26-ch-temporal-model/probe_jitter.py). This experiment varies **bridge sampling of native incident**, not screen positions, transport directions or native fill. The earlier periodic open-patch experiment is not evidence about these eight opaque faces.

#### What converges

Use the four offsets `(−¼,−¼),(+¼,−¼),(−¼,+¼),(+¼,+¼)` **in native cells**, in that order per accepted publication. This is the suggested half-cell sequence recentered to avoid a systematic quarter-cell displacement. Let `P_k` be the instantaneous sample at a fixed probe, `a` the **old** history weight. Before packing, `D_k=(1−a)P_k+aD_(k−1)`. A static scene converges to a **four-frame orbit**, not one field:

`D_k = Σ[j=0..3] (1−a)a^j/(1−a⁴) · P_((k−j) mod 4)`.

At `.75` the newest-to-oldest phase weights are `.36571,.27429,.20571,.15429`; averaging the four output phases gives exactly `ΣP_k/4`, **independent of a**. For each fixed phase its 2D spatial response is the same weighted sum of four **products** `Hx(o_x,ω_x) Hy(o_y,ω_y)`; only the equal cycle mean necessarily factors into two mean 1D responses. Requantizing display DC each attempt and nonlinear presentation slightly break the exact mean identity; the simulation includes both.

Two meanings of publication jitter give different predictions. Write `ω=2πf`, `f` in cycles/native cell, with sample locations relative to the probe centre:

- **Reweight within the 2×2 block**: use linear weights `½−o, ½+o` on the two centres on each axis. `H(o,ω) = cos(ω/2) + 2i·o·sin(ω/2)` (positive-exponent sampling convention). The four-phase mean is exactly the **original box**: `[½,½] ⊗ [½,½]`. A phase can sample native alternation, but its contribution cancels in the mean; residual imbalance appears as modulation, not as resolved detail.
- **Displace the entire box**: shift *both* native tap positions on each axis by `o`, linearly interpolate native irradiance, then average. `H(o,ω)=cos(ω/2)·[(1−|o|)+|o|exp(i sign(o)ω)]`. The cycle-mean 1D response is `h(f)=cos(πf)·[¾+¼cos(2πf)]`, the centred **`[1,7,7,1]/16`** kernel; in 2D it is the outer product, `h(fx)h(fy)`. This filter includes native samples **outside** the original block. The replay clamps at this square's same-material rim; mixed/open probes remain instantaneous. The Fourier expression applies away from boundaries.

| `f`, cycles/native cell | Original box gain, axis | Shifted mean, axis | Shifted mean, diagonal `(f,f)` | Shifted axis, including linear reader at original frequency |
|---:|---:|---:|---:|---:|
| 0 | 1 | 1 | 1 | 1 |
| .125 (8-cell period) | .92388 | .85623 | .73313 | .69403 |
| .25 (probe Nyquist) | .70711 | .53033 | .28125 | .21493 |
| .375 (aliases on probe grid) | .38268 | .21936 | .04812 | .01976 |
| .5 (alternating native cells) | 0 | 0 | 0 | 0 |

Decimation by two still folds frequencies separated by `.5` cycles/cell onto one probe frequency per axis. Bilinear reconstruction multiplies each spectral image by `sinc²(2fx) sinc²(2fy)` (normalized sinc), not an inverse of that folding. The table's last column is the component at the **original** frequency, not total aliased amplitude. A literal period of one native cell is already indistinguishable from DC on native centres. The visible two-cell *knee* is a change of bilinear slope at fixed knots, not a scene sinusoid at `.5`: the box already nulls that sinusoid. Jitter can reduce differences among neighbouring knot slopes, not move those knots or retain four independent sub-probe values in one stored DC. The fully dense AC is identically zero.

#### P1 static comparison, including the price in motion

Native inputs: 81 actual NW cell values; the unmodified projection exactly reproduces the 16 dense readback DC texels. For the other seven, **no native dump is present**. Use the preceding section's paired P1 inverse (actual before/12-sweep images) to estimate their native fields. Predict deltas relative to the observed baseline, same registration, `1..7` core and AgX. Every history update blends in linear coefficient space and repacks RGB9E5 before the next read. A fixed four-phase orbit is checked by exact packed repeat. Sparkle is RMS deviation from each pixel's own four-phase mean in displayed **linear Y**, before final sRGB quantization, pooled over eight cores. Static alternatives have zero *model-induced* sparkle on this frozen input.

| Model | Mean probe / all-interior / native-line p95 Y | Worst phase probe p95 | Contrast range, mean image | Sparkle RMS | Native median same / switch Y |
|---|---:|---:|---:|---:|---:|
| Observed baseline, linear terrain | .006319 / .003150 / .001115 | .006319 | 100% | 0 | .001379 / .258849 |
| Within-block weights, `.75` | .006309 / .003146 / .001115 | .006322 | 99.65–100.11% | .001105 | unchanged |
| Shifted box, `.25` | .005098 / .002673 / .001079 | .005338 | 95.57–98.75% | .003425 | unchanged |
| **Shifted box, `.75`** | **.005133 / .002685 / .001078** | **.005160** | **95.69–98.77%** | **.000886** | unchanged |
| Shifted box, `.9375` | .005232 / .002694 / .001078 | .005236 | 96.02–99.20% | .000203 | unchanged |
| Shifted box, `.98` | .005237 / .002674 / .001076 | .005237 | 96.31–103.26% | .000056 | unchanged |
| **Mean footprint evaluated once**, linear terrain | .005134 / .002679 / .001078 | .005134 | 95.63–98.72% | 0 | unchanged |
| Bounded terrain cubic on original publication | .003727 / .003209 / .003199 | .003727 | 96.74–104.07% | 0 | unchanged |
| One-sided medial 1–2 on native field, linear terrain | .003352 / .001813 / .001056 | .003352 | 84.57–101.37% | 0 | .007744 / .008929 |

Shifted `.75` mean contrast in W/SW/S/SE/E/NE/N/NW order: **96.89 / 98.09 / 96.70 / 96.79 / 97.93 / 96.19 / 95.69 / 98.77%**. Even the individual-phase extremes (93.94–99.69%) pass 82–108%. The pooled knee passes `.0084` and is below the historical `.0068` reference, **as is the current P1 baseline**; it misses the stricter matched-P1 `.0036` target from the failed-fill evaluation.

The NW native same-side median passes `.0014` because no native word changes. The switch median fails `.005` by **52×**; its named `.392107 → .056959` step remains `.335149 Y`. This is upstream of both jitter and EMA. At the corresponding displayed cell centres the predicted difference is **.0386 → .0346 Y** (different space and metric); there is modest softening, not evidence that viewers see a raw `.335` pixel edge. In contrast, the sparkle miss at `.75` **survives output quantization**: across pillars 85–98% of core pixels change at least one 8-bit sRGB channel code over a cycle, with per-face p95 range 2–4 codes. The slowed animation shows the affected pixels; it is not a perceptual threshold or an engine movie.

#### Acceptance time, storage and choice

The `.75` pole has mean age 3 accepted attempts, effective length 7 for independent noise, fresh-step residual `.75⁴=.316` after four. Deterministic phases are not seven independent transport solves. To isolate publication lag, scale the real NW native field from off to on and back, across all four starting phases. Compare the packed result to the final goal **at the matching phase**. The worst sustained t90 below is for fresh input / four equal quadrant contributions / light entirely in the last quadrant. These are controlled toggle simulations, not live lamp timings.

| History weight | t90 in accepted attempts (fresh / ramp / last) | Worst residual after four, ramp / last |
|---:|---:|---:|
| 0 | 1 / **4** / **4** | 0 / 0 |
| .25 | 2 / 4 / 5 | .088 / .268 |
| .75 | 9 / **10** / **12** | .517 / .763 |
| .9375 | 37 / 38 / 40 | .855 / .941 |
| .98 | 117 / **119** / 120 | .951 / .981 |

The previous packed angular lamp fixture gave **4 without EMA, 11 at `.75`**; these spatial-input controls bracket 11 for warm transport. `.98` clears the `.0001 Y` pooled sparkle gate, but takes about two seconds for the ramp at 60 accepted attempts/s. Packing can stall small changes at a large pole. An edit that opens/closes a wall can retain wrong-side lighting until history is invalidated; reset affected topology/support on the first usable new field. A moving light or occluder leaves a world-space trail (mean lag ~3 cells at 1 cell/accept and `.75`); a passive particle moving through a static field does not leave its silhouette in lighting history. No dig or particle capture was available. To preserve determinism, index the fixed sequence by **accepted** publication, with cold/rebase initialized from current valid input. Reject/hold must not swap history or consume a phase. Resetting on every change gives up accumulation and cannot make a stale transport quadrant current.

The integration point would be **`hrcBridgeCH`**, after writing `g_hrc_feedback_ch_out` from the existing instantaneous projection, before writing the display DC/AC. Read prior *display* coefficients, not packed words as numbers; repack the output. Guard phase sampling by dense, compatible support. In the core only DC history is needed; do not let old mixed-probe AC leak into a new sink. A full Format C history is `512² × (8+20) B = 7 MiB` per side, **14 MiB/pair**. A standalone pair costs **+14 MiB**. The accepted/candidate display slots already exist (`candidateFineCH_`, `acceptedFineCH_`, `m_fine_read`); a fused bridge that can use them directly needs **0 additional field MiB**, but adds an accepted-history read (up to **7 MiB/attempt** for full CH, **2 MiB** for a whole DC plane). The existing candidate write remains. A shifted per-phase box touches up to **9** distinct native incident words vs 4 for in-block weights; the deterministic mean uses up to 16. Material checks, packing and bandwidth still cost work. No GPU ms result is claimed.

**Choice for the look:** the medial blend scores best on static grid-line and all-interior knees but fails both native medians. Terrain cubic keeps contrast close and cuts probe-line knees more than jitter, but nearly triples native-line p95; inspect the displaced curvature before choosing it. For a modest static improvement with the original native source, the **single-pass mean footprint** gives the shifted-box appearance without flicker and preserves contrast. **For temporal response keep instantaneous publication**: the folded footprint and the cubic have no added history lag. Do not promote a jitter/EMA lane. If continuity of the seed switch is an acceptance requirement, fix or redefine the buried front-face source independently; a smoother screenshot alone cannot pass it.

Replay from the checkout: `OPENBLAS_NUM_THREADS=1 python3 -B docs/superpowers/evidence/2026-11-26-ch-temporal-model/probe_jitter.py`. `--diag` selects the input diagnostics root; `--output` selects an existing directory for the animation. The tables are stdout.

### Native cross and bridge budget

The optimization retains the approved instantaneous `[1,7,7,1]/16`
display-DC footprint and the independent native cross. The filter works one
probe and sector at a time: reuse the four native centre values and eight
axial halo values, apply the original border normalization to each tap, then
reduce the four taps in their original order. Store one raw and one
sink-masked filtered sum per sector and probe. The bridge reads the pair once;
feedback uses only the raw sum. The display and feedback layouts, background
cubic and terrain taps do not change.

The old filtered scratch was `8 × 1024² × 12 B = 96 MiB`. The paired scratch
is `8 × 512² × 24 B = 48 MiB`, confirmed at 1 KiB device alignment. This
does not change the separate retained 96 MiB of raw draw sectors or any
accepted/candidate field.

Performance capture inputs are pinned in `out/diagnostics/hrc-budget/`:
**A** is the archived Stage 1 control executable before Format C (runtime
shaders match `bdd9159e`), **B** is `1cc66e0a` plus the approved footprint,
**C** is the initial fused-fit trial, and **D** keeps the paired reduction and
shared fetch but retains the original fits. The primary pose is the
original background evaluation `(35.087, 26.986)` m / `7.880` m. All runs use
frozen tick zero, Lighting Lab, seed 42, P1, sky hour 8, manual EV0 and bloom
off. A same-build A/A pair and order-balanced A/B, B/C and A/C pairs check
drift. Per-dispatch markers (not standalone diagnostic-fixture totals) and
the established complete-submission query supply timings. The far
`(283.363, 178.386)` / `11.756` pose supplies the registered pillar scores.

The following numbers describe the **rejected C trial**, not D. An
old/new Vulkan byte comparison found changes in the packed AC scales at
cancellation cases even though the image scores passed. Restoring the old
harmonic loop order made all fixture feedback words match, but one display
AC record still differed even though all its input sector sums matched
bit-for-bit. Keeping separate reductions after the shared fetch made all
feedback, display DC and display AC words match the old shader for all four
fixture probes. See `out/diagnostics/hrc-budget/byte-oracle-*.log`.

| Vulkan GPU interval (ms) | A | B | C (trial) | B−A pairs | C−B pairs |
|---|---:|---:|---:|---|---|
| Source | .0979 | .0973 | .0990 | +.0001, −.0010 | +.0006, +.0026 |
| Trace (per dispatch) | .4292 | .4281 | .4538 | −.0007, −.0037 | +.0232, +.0247 |
| Upsweep (per dispatch) | .2644 | .2657 | .2653 | +.0020, −.0011 | +.0003, −.0002 |
| Sky | .0761 | .0764 | .0766 | +.0001, −.0002 | +.0000, +.0005 |
| Downsweep (per dispatch) | .1640 | .1640 | .1645 | +.0003, −.0011 | +.0004, +.0001 |
| Draw | 1.5908 | 1.6099 | 1.1792 | +.1989, −.1385 | −.4680, −.0042 |
| Accumulate | .1675 | .1684 | .1684 | +.0017, −.0007 | −.0000, +.0002 |
| Filter | .0720 | .5286 | .4723 | +.4574, +.4557 | −.0546, −.0574 |
| Bridge | .3574 | .6776 | .2035 | +.3224, +.3405 | −.4709, −.4716 |
| Background | .2018 | .1911 | .1916 | −.0105, −.0129 | +.0001, +.0001 |
| Opaque terrain | .0489 | .0469 | .0469 | −.0017, −.0017 | +.0004, +.0004 |
| Complete submitted frame | 8.5750 | 10.3578 | 8.6485 | +3.4534, +1.9411 | −.7747, −.6705 |

Columns A/B/C are medians of paired-cohort run medians, not pooled
dispatches. Full run values and quartiles are in
`out/diagnostics/hrc-budget/summary.txt` and `*/{frames,stages}.json`.
C's filter/bridge IQRs were .012–.033/.004–.007 ms; A/A changes in those
medians were −.00021/+.00016 ms. The combined paired saving was .525–.529 ms.
The filter still costs more than the old scalar pass; keeping the native
cross trades that cost for the unchanged smoothing, not a new low-resolution
kernel. The bridge is faster than the old single projection because both
fits now read already reduced sectors.

The exact A/C frame deltas were **−.0064 and +.2260 ms**, against C IQRs
of **2.013–2.178 ms**. A/A differed by **+.2219 ms** and the two original A
brackets drifted **1.628 ms**. The budget returned to the same order on this
machine, not demonstrable equal time or a return to the historical 7.24755
ms point. Upsweep and downsweep show no code-correlated slowdown in either
balanced comparison. Trace and draw move despite identical B/C transport
SPIR-V (ignoring debug data and binding IDs). The older fixture's absolute
totals cannot isolate a driver effect from workload or run conditions.

The two real far captures measure pooled pillar slope-break p95
**.005123 → .005106 Y**, all-interior **.002669 → .002669**, native-line
**.001027 → .001031**, and contrast retention **100.00–100.36%**. No far
central-crop pixel changed by more than one RGB code. Across the four B and
four C background captures, the fixed-site h=6 knees were
**.000857–.000937 → .000894–.000937 Y** (medians .000865 → .000899); all
stay below .000979. In the two paired near comparisons, .003% and .548% of
central pixels changed by more than one code (maximum 4), so whole-scene
pixel identity is not claimed. Captures are `far-{b,c}/frozen.png` and
`{09-b,10-c,11-c,12-b}/frozen.png` under the same evidence directory.

#### Byte-compatible shared fetch (D)

| Vulkan GPU interval (ms) | A | B | D | B−A pairs | D−B pairs |
|---|---:|---:|---:|---|---|
| Source | .09750 | .09734 | .09723 | +.00006, −.00104 | +.00102, −.00102 |
| Trace (per dispatch) | .42743 | .43056 | .42768 | −.00069, −.00374 | −.03555, +.02269 |
| Upsweep (per dispatch) | .26455 | .26499 | .26454 | +.00197, −.00114 | +.00010, +.00014 |
| Sky | .07616 | .07638 | .07642 | +.00013, −.00018 | +.00003, −.00035 |
| Downsweep (per dispatch) | .16416 | .16379 | .16411 | +.00032, −.00112 | +.00104, −.00072 |
| Draw | 1.59564 | 1.60497 | 1.41326 | +.19893, −.13845 | −.65072, +.13939 |
| Accumulate | .16725 | .16820 | .16875 | +.00168, −.00069 | +.00094, −.00051 |
| Filter | .07209 | .52721 | .47183 | +.45738, +.45567 | −.05469, −.05450 |
| Bridge | .35751 | .67812 | .33641 | +.32243, +.34050 | −.34067, −.34082 |
| Background | .20205 | .19087 | .19083 | −.01046, −.01285 | +.00016, −.00035 |
| Opaque terrain | .04879 | .04686 | .04655 | −.00166, −.00174 | +.00054, −.00032 |
| Complete submitted frame | 8.36991 | 10.56294 | 9.03921 | +3.45343, +1.94114 | −.50703, −.33717 |

These aggregates include the original A/B runs and the D cohort, with
pair-level effects kept separate. D's Filter IQRs were .011–.043 ms and
Bridge IQRs .006–.013 ms. Both orderings recover .395 ms of Filter+Bridge
marker time, mostly from sharing the reduced sector fetch; the harmonic
reductions remain independent. D−A complete frame deltas are **+.217 and
+1.309 ms**, below D's **2.021–2.543 ms** IQR spread. Exact whole-frame
recovery is inconclusive. The trace and draw do not show a consistent
directional change; neither sweep reproduces the historical fixture's
reported 1.7× slowdown in the same-machine comparisons.

At the fixed background sites D yields **.000825–.000937 Y** for h=6,
below .000979, with contrast .28161–.28166. The initial far B/D pair
gives pooled pillar slope-break **.005106 → .005150 Y** (target .005133),
all-interior **.002675 → .002676**, and native-line **.001036 → .001036**.
Only .024% of central pixels differ by more than one code, versus .554%
between the two available B captures. A repeat is needed for the tight
pillar threshold; this first D result is not a numerical pass.

Two more order-balanced B/D pairs and a B/B control were captured with
identical binary and shader hashes. The three-pair median is
**.005106437 → .005137497 Y**, missing the .005133 ceiling by **.000004497 Y**.
Paired changes are +.000043794, +.000042956 and 0 Y; the same-build B/B
control changes by +.000057066 Y. This does not resolve a visual regression
above repeat variation, but it does not clear the numerical gate. No
commit was made on this evidence. See
`out/diagnostics/hrc-budget/pillar-repeat.txt` and its `q01-b`–`q06-b`
frozen captures.

The D timing/quality witnesses are `out/diagnostics/hrc-budget/d*` and
`summary-final.txt`. The four-probe byte comparison is
`byte-oracle-separated-fits.log`; this is not full-world bit verification
or a DXIL/D3D12 result.

The final source passed format fix/check and semantic style, Vulkan SPIR-V
validation (24 B stride), Dev routine **58/58** and GPU validation **15/15**.
The GPU run included the P4 anisotropy-bit and both background cubic fixtures.
The tested Filter and Bridge SPIR-V matched the profiled SPIR-V after debug
data was removed.
