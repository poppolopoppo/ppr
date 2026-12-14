# cavity-ao

- **effect:** Derive AO from height cavities and keep it relative to the surface.
- **when_to_use:** Every terrain material; especially mortar, pores, fractures and crystal pockets.
- **inputs:** Final height map.
- **recipe:** `hbao` (Radius 0.05-0.3, Angle Bias 10-30, Depth Scale 0.05-0.2, Quality 4-8, Intensity 0.5-2) or `occlusion2` (Radius 1-4, Strength 0.3-1.0, Quality 1-3) -> `gaussian_blur` (param1 1-4) -> Material AO.
- **params:** hbao radius 0.05-0.3, angle bias 10-30, depth scale 0.05-0.2, quality 4-8, intensity 0.5-2; occlusion2 radius 1-4, strength 0.3-1.0, quality 1-3.
- **drives:** AO
- **stylization_notes:** AO is relative obstruction, not black paint. Keep open faces near white and cavities 0.1-0.4 darker. Blur/denoise the HBAO output.
- **failure_modes:** AO painted as black; AO derived from albedo; excessive blur; flat white map.
- **seen_in:** [1215, 2014, 129]
- **validation:** fallback renderer; passed gates in basalt, masonry, pumice
- **validated:** true
