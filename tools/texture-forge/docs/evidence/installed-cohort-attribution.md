# Installed seed-11 cohort: three QA failures

Measured the checked-in DDS with the matching retained `cohort-r1` source PNG
(`cohort-r1-packed` for ARH). Both hashes matched the saved QA report. The
release `texture_forge_mips_tests --measure --dump-levels` produces the
uncompressed reference and decoded DDS at each extent. Recomputing the errors
independently from those role-space samples separates source/filter variation
from codec error. Values below are rounded.

| Asset | Source and filter | Compression and measurement |
| --- | --- | --- |
| `sulfur_normal` | Median reference tilt drops from 30.68° at 256² to 27.00° at 128² and 20.78° at 64². The filter reduces normal relief as expected. | Reference vs. decoded angular RMS/p99 are 3.02°/8.93°, 3.52°/9.40°, and 3.19°/8.05° respectively. Independent vector-angle calculations reproduce the tool to 0.000002°. No seam or flat-normal failure here. |
| `arh_water` | Green is 24–36 at the base, 24–34 at 64², and 26 at the tail. The actual ARH consumer is the showcase cyan insert (authored roughness 0.48); particle water has no surface binding. | BC7 green p99 at 64² is 5 byte values. The filtered and decoded tails are both 26, so the roughness error is `0.48 × 5/26 = 0.09231`. Recomputing with a common tail produces the same result. |
| `lighting_showcase` formations | Reference alpha repeat-jump p99 across U is 0 at 512², 0.04314 at 64² and 0.16912 at 16² after wrapped filtering; across V it is 0.07745, 0.24510 and 0.22745. | The largest added bilinear/trilinear jump is 0.16422/0.12482 at 16². Alpha alone reproduces the bilinear error there; interior 4×4 boundaries on that axis have an added p99 of 0.18088. At 64² the U repeat error of 0.11225 does exceed its comparable interior p99 of 0.06029. This separates source/mip variation from BC7 error and shows that the codec error also exists away from the repeat cut. |

For `arh_water`, a 4× green gain before compression preserves the unquantized
green-to-tail ratio. On the matching source it reduces the worst roughness p99
from 0.09231 to 0.04981 (32²); the tail remains exact and worst bilinear/trilinear
error is 0.02794/0.01982. The packer applies this gain only to `arh_water` and only
when it fits without clipping. AO, height and alpha source planes are unchanged.
The installed DDS are the original cohort.

No changes were made to sulfur relief, background filtering, or gate limits.
The retained cohort still reports `angular_p99`, `angular_rms`,
`bilinear_edge_p99`, `roughness_p99`, and `trilinear_edge_p99`. This evidence does
not grant exceptions to other assets or to new hashes.
