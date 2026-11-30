# QA exception policy

## Granted exception — release-r3

Seed 11, SDXL-Turbo at 4 steps and guidance 1.0. The failing assets, their
measured values and their cooked DDS hashes are in `exception.json`; the
readable summary is `exception.md` in this directory.

- Inventory: 196 of 196 textures measured.
- Failing assets: 65, across 235 measured rows.
- Gate thresholds are **unchanged**; every failure remains in the QA record.
- The exception binds to the DDS SHA-256 of each listed asset and expires with
  those bytes. It grants nothing to a later regeneration.

What the two worst cases actually are, from the phase-rolled views:

- `background_frontier_caverns` at 64² — a one-texel compression fringe along
  the binary alpha stencil edge. The tile joins are clean in the difference
  image. The seam statistic includes alpha, which is why this layer dominates.
- `arh_crystal` at 32² — compression error along the edges of the bimodal
  roughness map (matte host against polished facets). The ratio
  `authored × G / reference` amplifies exactly there.

Neither is a visible repeat line. They are edge-compression artefacts on
binary and bimodal content at mid mips.

## Forward decision — replace hash-scoped exceptions with a generation report

Owner decision, 2026-11-30: **the next time an exception is required, change the
error gate into a generation report rather than binding a hash to every
texture.**

The reason is cost, not principle. Re-issuing a hash-scoped exception requires
listing every failing texture against every threshold whenever a low-resolution
mip threshold or the reference art changes. That work grows with the cohort and
is repeated on each regeneration, while the information it carries — which
assets exceed which limit, and by how much — is a report, not a permission.

The generation report should therefore record, per run:

- the measured distribution per gate and role, not only the failures;
- the offending assets with their worst ratio and the level where it occurs;
- the phase-rolled view for each worst case, so the disposition can be judged
  from the texture rather than from a number;
- one signed disposition for the run, with the reason;
- the run identity (seed, profile, schedule, encoder and measurement tool
  digests) so the report is reproducible.

It should **not** enumerate per-texture hashes as the unit of approval. Hashes
remain in `cook.json` for provenance and byte comparison; they stop being the
key the gate is argued against.

This is a future work item; the current release uses the exception above.
