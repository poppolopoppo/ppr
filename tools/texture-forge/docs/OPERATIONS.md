# Texture Forge operations

Install Forge and the opt-in native tools using the [quick start](../README.md).
The commands below run from the checkout root with a final-schema scratch pack
already prepared. Set `pack` to its path inside the checkout and use a fresh
`run` directory for each attempt:

```sh
forge="$PWD/tools/texture-forge/.venv/bin/forge"
pack=path/to/final-schema-pack
run=tools/texture-forge/output/run-01
```

## Native tools

For `cook`, put `texture_forge_encode` on `PATH`, set
`TEXTURE_FORGE_ENCODER` to its absolute path, or pass `--encoder /path/to/binary`.
For `validate`, use `texture_forge_mips_tests` on `PATH`,
`TEXTURE_FORGE_MEASURE`, or `--measure /path/to/binary`. Run both from the
same opt-in build. For example:

```sh
bin="$PWD/out/build/texture-forge/tools/texture-forge/encode"
export TEXTURE_FORGE_ENCODER="$bin/texture_forge_encode"
export TEXTURE_FORGE_MEASURE="$bin/texture_forge_mips_tests"
"$TEXTURE_FORGE_ENCODER" --version
```

## Regenerate one material

Use a separate preview run. Supply the material ID to `generate` and the
albedo source stem to `pack`:

```sh
preview=tools/texture-forge/output/preview-01
"$forge" generate --pack-root "$pack" --material glow_rock --mode procedural \
  --seed 11 --output-dir "$preview/generated"
"$forge" pack --pack-root "$pack" --stem stone --generated-dir "$preview/generated"
```

Replace `glow_rock` and `stone` with your own ID and stem. For a DDS preview,
use a scratch pack whose complete inventory matches the preview inputs.
`cook` walks all registered textures in the supplied pack; a partial generation
run cannot cook a larger pack. See [Adding a material](ADDING-A-MATERIAL.md)
for the required bindings and sidecar planes.

## Full cook and repeatability

For a full scratch run, omit `--material` and `--stem`. Use `--mode procedural`
for a CPU run; for diffusion use `--mode diffusion --model-dir <local-checkpoint>`
with the required authoring inputs. Pass `--authoring-root` to `generate` to
select an inputs-only tree other than `tools/texture-forge/authoring`.

```sh
"$forge" generate --pack-root "$pack" --mode procedural --seed 11 \
  --output-dir "$run/generated"
"$forge" pack --pack-root "$pack" --generated-dir "$run/generated" \
  --output-dir "$run/packed"
"$forge" cook --pack-root "$pack" --generated-dir "$run/generated" \
  --packed-dir "$run/packed" --output-dir "$run/cooked"
"$forge" validate --pack-root "$pack" --generated-dir "$run/generated" \
  --packed-dir "$run/packed" --cooked-dir "$run/cooked" > "$run/qa-before.json"
```

Keep `generation.json`, `packing.json`, and `cook.json` with their files. To
check repeatability, run the same commands into a second fresh directory on
the same host with the same seed, authoring inputs, pinned model, tool build
and settings. Compare the file hashes in `generation.json` and `packing.json`
and the DDS hashes in `cook.json`. Generation records the model and per-sample
seeds when diffusion is used. `validate` checks one run; the two-run comparison
and visual review are separate checks.

## Publish and verify

Use a clean Git baseline for the paths you intend to install, and stop
consumers that read the pack during publication. Keep the QA report and run
receipts in scratch. Stage only the DDS files and any explicit pack metadata
changes intended for publication; `cook.json` is not a pack file.

For a pack with the existing `textures/<basename>.dds` layout, stage all cooked
DDS files as follows:

```sh
mkdir -p "$run/publish/textures"
cp "$run/cooked/textures/"*.dds "$run/publish/textures/"
"$forge" publish --pack-root "$pack" --candidate-dir "$run/publish"
"$forge" validate --pack-root "$pack" --generated-dir "$run/generated" \
  --packed-dir "$run/packed" --cooked-dir "$run/cooked" --published > "$run/qa-after.json"
```

For a targeted publication, put only the selected changes in a fresh candidate
directory. Use `--remove` once per explicitly retired pack-relative path.
After publication, review the Git diff and check `qa-after.json` for an empty
`violations` list. `--published` reads DDS via the installed descriptors and
checks their hashes against the original cook receipt.

## Recovery

If a publish is interrupted, leave `.forge-pending.json` and `.forge-stage/`
in place. With pack consumers still stopped, inspect the pending paths and use
one of:

```sh
"$forge" recover --pack-root "$pack" --resume
"$forge" recover --pack-root "$pack" --rollback
```

`--resume` installs the staged bytes; `--rollback` restores the recorded Git
baseline for the transaction's paths. If either command rejects unrecognized
bytes, investigate the unexpected modification before retrying. A completed
publication clears the pending receipt. To undo a completed publication, revert
its Git commit if committed; otherwise restore the specific changed paths from
the baseline and remove only the known new files listed in the candidate.
