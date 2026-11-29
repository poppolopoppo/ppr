# v16: unify final geometry finishing + review fixes

## Goal
One geometry convention from solve to shipped normal, correct channel
semantics, constituent-mask ownership through apron/vein composition, and
cleanup of the defects Astra's review proved. No new art direction.

## Architecture
The height field stays the single source of truth. A single `normal_strength(size)`
convention (4.0 per 128 px -> 8.0 at 256) is used by the solver's normal,
the adoption clamp, the shipped encoding and the manifest report. Material
ownership is carried as a mask from composition (gem apron, ore veins) into
the channel writers instead of being reconstructed from saturation. Pins stay
as approved overrides but are labelled as such and always carry measured
results.

## Global constraints
- Never relax a gate. Never special-case the validator.
- Every field periodic: wrapped sampling for seating and composition.
- Stage B torch-free; exporter stays torch-free at import.
- Deterministic; `--no-gpu` A/B bit-identical.

## Tasks

### Task 1: periodicity + dead code (v15 regressions)
- [x] Test: edge-seated crystal == rolled interior (final height).
- [x] Fix `gem_relief.seat()` to sample the neighbourhood with wrapped indices.
- [x] Remove dead rock-chip path in `gem_paint`; remove the no-op contact
      ring multiply; correct the coverage comment (measured per cluster).
- [x] Suite green.

### Task 2: cavity polarity + AO band
- [x] Test: synthetic pit is bright in `cavity_data`, hill is dark.
- [x] `cavity_data`: `blur7 - blur2` (bright = crevices). `ao_from_height`:
      subtract the same crevice term (darken pits, not peaks).
- [x] Suite green.

### Task 3: one normal convention
- [x] Test: for an adopted material the encoded normal's mean |n.xy| is
      within [0.60, 1.60] x the default anchor; the manifest reports the
      measured encoded value, not the pre-composition solve.
- [x] `pprdif/channels.py`: `normal_strength(size)`; `normal_of` default
      uses it; `normal_magnitude` measures the ship convention.
- [x] `adopt_height` clamps at the ship convention; exporter reports
      `normal_mean` measured from the encoded PNG after gem relief.
- [x] Gems/ores: documented explicit departure (modelled relief).

### Task 4: constituent-mask ownership
- [x] Test: apron returns an ownership mask with rock dabs cleared and gem
      dabs added; ore veins return their placement mask.
- [x] `gem_embed_apron -> (alb, own)`; exporter downscales and passes it as
      `mineral_mask`. `ore_veins(..., return_mask=True)`; channel writers use
      that mask instead of `_mineral_footprint`/saturation.
- [x] Gem host transmission drops to ~0.04 (crystal-only translucency).

### Task 5: semantics + reporting cleanup
- [x] Wetness: per-family factor (metal_ore 0.15, crystal 0.25, cavern 0).
- [x] `_augment_score`: penalise extreme detail gain (grain) and hue drift.
- [x] Manifest: `adopted`/`pinned` labelled distinctly; measured normal and
      roughness values recorded.
- [x] `--no-gpu` cache miss logs a warning.
- [x] Docs: README/ARCHITECTURE drift, exporter comments, CHANGES, ledger,
      design doc §2e addendum.

### Task 6: verification
- [x] Full suite; GPU export (`--aug-candidates 2`); `app.game --validate-worldgen`;
      coverage 20–35%; two `--no-gpu` runs identical; default pack untouched.
