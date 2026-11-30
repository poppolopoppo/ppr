# Production generation review

The comparison used the pinned SDXL-Turbo revision
`71153311d3dbb46851df1931d3ca6e939de83304`, seed 11, four steps and guidance
1.0. Candidate 0 kept its original seed in every one-versus-two comparison.
The same recorded Turbo samples drove both sides of the comparison, so changes
in the cooked swatches came from the candidate choice rather than a reroll.

## Work removed without changing the output

A full before/after run with a deterministic fixture sampler measured the
following counts. Both runs used the release native encoder and started with
cold cook caches.

| Work or output | Before | After |
| --- | ---: | ---: |
| Family anchors | 37 | 23 |
| Sampler calls | 165 | 151 |
| Inversion solves | 63 | 22 |
| Augmentation restorations | 174 | 116 |
| Generated PNGs | 400 | 340 |
| Packed PNGs | 48 | 48 |
| Cooked DDS | 196 | 196 |

Every retained PNG and all 196 DDS matched by SHA-256. The fixture run
observed `162.3 → 148.5 s` for generation, `0.98 → 0.73 s` for packing and
`317.9 → 324.7 s` for cooking. The runs overlapped; those are wall-clock
observations. The counts and file hashes establish the work removed and the
output parity.

## Candidate count

With actual Turbo samples, 34 of the 58 augmented stems produced identical
generation PNG hashes with one or two candidates, including every output plane
of those stems. Production uses one candidate for those 34 stems under the
reviewed seed and default schedule. The other 24 keep two; other seeds and
comparison schedules also keep two.

The targeted native cook compared 16 materials at 18 and 37 pixels per period,
with neutral and raking light in colour and grayscale. Ten pairs were
DDS-identical, including the iron and masonry controls. Coal, quartz, salt,
snow, sulfur and water differed by at most 1.41, 1.74, 3.24, 6.10, 1.49 and
0.81 display codes respectively, measured as the mean absolute pixel difference
across each pair's most different swatch. Quartz remains a weaker silhouette
comparison at 18 pixels, and the water swatches are texture-only controls.

| Native metric | One candidate | Two candidates | Raw limit |
| --- | ---: | ---: | ---: |
| Coal surface bilinear edge p99 | 0.04265 | 0.02304 | 0.03 |
| Coal surface trilinear edge p99 | 0.03156 | 0.01817 | 0.03 |
| Salt normal angular p99 | 8.152° | 7.751° | 8° |
| Sulfur surface bilinear edge p99 | 0.03088 | 0.02696 | 0.03 |
| Sulfur surface roughness p99 | 0.05224 | 0.05626 | 0.05 |
| Quartz surface bilinear edge p99 | 0.02647 | 0.03677 | 0.03 |
| Quartz surface roughness p99 | 0.05644 | 0.05644 | 0.05 |

The native measurements cover the selected materials' bound textures. Both
variants measured all 45 of those texture bindings and still failed raw gates.
The candidate budget keeps the existing two-sample output in every case where
the outputs differ.

The full Turbo swatches preserved the procedural rehearsal's strongest cues:
gneiss bands, pumice pores, rounded dolomite, cubic salt and soft snow
aggregates. Coal's 18 px raking grayscale p5/p50/p95 were `27/29/32` against
`25/26/27` before retuning. Diamond's effective roughness p50 was `0.796` at
18 px and `0.825` at 37 px; the quartz values were `0.788` and `0.831`.
The short-scale raking grayscale gem silhouettes and the ice streaks are
less distinct. These are studio swatches rather than in-game motion tests.

The compact per-material augmentation prompts fit the two 77-token
encoders. A separate audit found that the unchanged family-anchor prompts
still span 83–94 tokens and truncate part of their style suffix.
