# Material retuning: blind play-scale check

[Numbered swatches](play-scale.png) · [Reveal and provenance](play-scale.json)

Eleven materials were generated procedurally in scratch and cooked with the
release native encoder. The review combines those DDS with unchanged controls
from the [installed baseline](../play-scale-before/README.md). No cohort was
regenerated or published for this check.

In a self-review before opening the reveal, the twelve numbered swatches were
identified from the neutral and raking views. Directional bands separate
gneiss from granular granite; pits separate pumice from the rounded dolomite
aggregates. Salt retains square facets, snow remains light with soft aggregates,
and ice has continuous streaks. The elongated quartz and equant diamond
outlines are clearest at 37 px; the 18 px raking grayscale view is the least
distinct gem comparison. This is a procedural rehearsal, not a blind review
by independent raters or sign-off on a Turbo generation.

| Metric | Installed before | Scratch after |
| --- | ---: | ---: |
| Coal, 18 px raking gray p5/p50/p95 (display codes) | 25 / 26 / 27 | 27 / 30 / 33 |
| Diamond, 18 / 37 px effective roughness p50 | 0.043 / 0.045 | 0.795 / 0.841 |
| Amethyst, 18 / 37 px effective roughness p50 | 0.128 / 0.134 | 0.780 / 0.820 |
| Quartz, 18 / 37 px effective roughness p50 | 0.106 / 0.110 | 0.788 / 0.831 |

Bedrock, granite, calcite, gypsum, water, masonry and iron match the baseline
both in DDS hashes and in swatch pixels. Chlorine no longer receives solid
wear; its 18 px raking gray p5/p50/p95 are 111/113/114, versus 112/113/114.
