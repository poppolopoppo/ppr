# interlocking-granite

- **effect:** Interlocking feldspar/quartz/mica mosaic with grouped mineral patches.
- **when_to_use:** Granite, diorite, porphyry, terrazzo-like stone, and speckled crystalline rock.
- **inputs:** Cellular grain; scattered clasts; 3-5 mineral ramp.
- **recipe:** `voronoi2` (scale_x/y 16-40, randomness 0.7-1.0) + `splatter` (Count 20-60, Rnd Scale 0.2-0.5) -> `colorize` with 3-5 mineral stops -> `blend2`.
- **params:** feldspar 4-16 px; mica 1-5 px; grouped patches 20-45 px; voronoi randomness 0.7-1.0; splatter count 20-60.
- **drives:** albedo, height, normal, roughness
- **stylization_notes:** Mix three grain scales: coarse feldspar, interstitial quartz, fine mica. Group the patches; a uniform speckle reads as terrazzo.
- **failure_modes:** Terrazzo blobs; one clast size; no interstitial phase; mica lost at 64 px.
- **seen_in:** [950, 2014, 405]
- **validation:** fallback renderer; passed gates in granite
- **validated:** true
