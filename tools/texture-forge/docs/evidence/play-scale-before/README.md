# Play-scale baseline before material retuning

[Swatch sheet](play-scale.png) · [DDS and descriptor hashes, roughness medians](play-scale.json)

The sheet uses the installed seed-11 DDS. Columns compare coal with bedrock,
gneiss with granite, pumice with dolomite, calcite with gypsum, salt with snow
and ice, and clear quartz with diamond. Amethyst is included for the host
roughness check. Water, chlorine, masonry, and iron are the controls.

Read at 100% scale. Rows show 18 and 37 pixels per texture period, with neutral
and raking lights in colour and grayscale. The preview uses trilinear DDS
samples, Grid's translated patches, linear tint and variance around the decoded
albedo tail, and effective roughness from the decoded green tail. It applies
bounded orthographic relief and uses fixed studio lights for comparison.
Water and gas are texture controls; the sheet excludes their in-game refraction,
transport and background compositing.
