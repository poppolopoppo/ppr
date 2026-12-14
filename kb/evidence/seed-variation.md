# Graph seed variation

Two exports of the same CC0 graph (`615 Stylized Dirt`) with different node
seeds, rendered at 128² through the patched Material Maker 1.8 CLI.

| run | graph seed | albedo SHA-256 |
|---|---|---|
| A | 111 | `5e09c0bff34ab3321c1a2d7f728559f5b1c4056266ef7dbb78f616df7206e6b1` |
| B | 222 | `b1b7c868eaf6ba435f51994f1b9f3d18cf565f7232e13374f427cf782c8b9e4c` |

The differing albedo hashes confirm that the seed rewrite changes rendered
content, not only metadata.

## Applied in the full port

- **18** community sources record `seed_applied: true` in
  `kb/community-generated/manifest.json`.
- **49** keep their source-distinct pre-seed maps with `seed_applied: false`.
  The port has 58 unique primaries plus nine controlled repeat uses across
  eight sources (autunite/ruby/sulfur, basalt/gneiss, calcite/fluorite,
  diamond/salt, ice/polluted ice, dirt/laterite, obsidian/magma_rock,
  sand/snow).
- Crystal (`131 Purple Crystals`) reuses the round-2 export made with seed 1022,
  and uranium ore (`998 Kryptonite`, seed 1061) was re-exported with a different
  seed, so the explicit crystal/uranium requirement is met even though their
  sources already differ.
