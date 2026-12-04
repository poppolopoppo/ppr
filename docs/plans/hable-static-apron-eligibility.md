# Hable plan amendment: static slab apron eligibility

For a static, non-refracting partial apron, source alpha weights live RGB;
stored stage-A alpha retains the underlying sample's eligibility. Full opaque
coverage establishes eligibility. Visible optical contributions with unknown
mapping remain ineligible.

The apron still discards zero coverage and writes front depth wherever it
draws. This is a per-sample stage-A writer rule. Hable's seven-tap exact-one
test and the whole-ROI display gate are unchanged.
