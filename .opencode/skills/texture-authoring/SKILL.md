---
name: texture-authoring
description: >
  Use when adding a PPR worldgen element or material, regenerating its terrain
  maps, tuning procedural variety, or publishing and recovering a Texture Forge cook.
---

# Texture authoring

Use the [material and element data contract](../../../tools/texture-forge/docs/ADDING-A-MATERIAL.md)
for descriptor fields, roles, dimensions and channel meanings. Use
[native tool setup](../../../tools/texture-forge/docs/OPERATIONS.md#native-tools)
to locate the encoder and measurement tool. Work from the checkout root.
The shipped `assets/worldgen/default` descriptors are still pre-cutover;
use a final-schema scratch pack until that cutover is published.

## Add an element

1. In the scratch pack, add `elements/<element>.toml` and register it in
   `pack.toml`. Copy the shape of the
   [sandstone element](../../../assets/worldgen/default/elements/asset-element_sandstone.toml)
   and author the physical properties for the new element. Add
   `materials/<material>.toml` and its own registration. Start from the
   [fixture material](../../../tools/texture-forge/tests/fixtures/pack/materials/glow_rock.toml)
   and set its `element` reference. To place the material in a world, add it
   to that world's palette as in the
   [Frontier descriptor](../../../assets/worldgen/default/worlds/asset-frontier.toml);
   preserve existing IDs.
2. Register the albedo, normal and, for a terrain material with relief, the
   surface descriptor under `textures/`. Set the material's appearance
   references to the registered keys. Derive `stem` from the albedo
   descriptor's source basename without its extension and register the surface
   as `arh_<stem>`. Use the [fixture registrations](../../../tools/texture-forge/tests/fixtures/pack/pack.toml)
   and [texture templates](../../../tools/texture-forge/tests/fixtures/pack/textures/)
   for the binding; the normal can have its own basename.
3. Select a family for the new stem in
   [`FAMILY_OF`](../../../tools/texture-forge/forge/structure.py) and choose an
   explicit seed. Generate the albedo, normal and all four
   [surface input planes](../../../tools/texture-forge/docs/ADDING-A-MATERIAL.md#channel-layout).
   For a new stem, review `normal_depth` in
   [`authoring/structure/calibration.toml`](../../../tools/texture-forge/authoring/structure/calibration.toml);
   diffusion requires an entry for the stem. If the asset needs a spatial
   emissive mask, pass `--mask-stem`
   with its stem when packing.
4. Run the commands below. Validate the scratch cook before publishing;
   publish the candidate and validate again with `--published`. Inspect the
   maps and compare a repeat run before promoting the change.

`forge publish` accepts `pack.toml` and texture files under `textures/`. It
does not install element, material or world TOMLs. Author those as normal
repository edits and include them in the same content change. If a destination
manifest or texture descriptor is being changed by Forge, leave its destination
at the Git baseline and put the edited copy in the candidate. Stop pack
consumers before publishing. Use a fresh candidate directory containing only
intended pack-relative changes; pass `--remove <path>` for each intended
retirement.

For a complete pack, also check each affected world's installed texture
closure with the headless game command. For example, with the Linux Dev
executable and `pack` set to the pack's absolute path:

```bash
out/build/clang-dev/game/app.game --validate-worldgen \
  --worldgen-root="$pack" --worldgen-profile=frontier
```

Use the affected profile names, and inspect the material in the relevant
worlds for visual sign-off. The offline fixture below cannot exercise these
world checks.

## Worked example: add the fixture's stone element and cook its maps

The checked-in fixture provides the material and texture templates; the example
adds the element those materials reference. Both materials share the fixture's
texture inventory, so a single selected material supplies all textures for
this cook. This is an offline Forge check; the fixture has no world to launch.
Run with Bash and existing CPU encoder and measurement binaries:

```sh
set -euo pipefail
repo=$PWD
forge="$repo/tools/texture-forge/.venv/bin/forge"
bin="$repo/out/build/texture-forge/tools/texture-forge/encode"
encoder=${TEXTURE_FORGE_ENCODER:-"$bin/texture_forge_encode"}
measure=${TEXTURE_FORGE_MEASURE:-"$bin/texture_forge_mips_tests"}
work=$(mktemp -d "${TMPDIR:-/tmp}/forge-authoring.XXXXXX")
export PYTHONDONTWRITEBYTECODE=1

cp -R "$repo/tools/texture-forge/tests/fixtures/pack" "$work/pack"
mkdir "$work/pack/elements"
cp "$repo/assets/worldgen/default/elements/asset-element_sandstone.toml" \
  "$work/pack/elements/stone.toml"
cat >> "$work/pack/pack.toml" <<'TOML'

[assets.stone]
kind = "sim.element"
descriptor = "elements/stone.toml"
TOML
git -C "$work" init -q
git -C "$work" add pack
git -C "$work" -c user.name='Forge example' -c user.email=forge@example.test \
  -c commit.gpgsign=false -c core.hooksPath=/dev/null commit -qm 'Scratch pack baseline'

pack_args=(--repo-root "$work" --pack-root pack)
material=glow_rock
stem=stone
seed=11

generate_and_cook() {
  local run=$1
  "$forge" generate "${pack_args[@]}" --material "$material" --mode procedural \
    --seed "$seed" --cache-dir "$work/cache" --output-dir "$run/generated"
  "$forge" pack "${pack_args[@]}" --stem "$stem" --generated-dir "$run/generated" \
    --output-dir "$run/packed"
  "$forge" cook "${pack_args[@]}" --generated-dir "$run/generated" \
    --packed-dir "$run/packed" --output-dir "$run/cooked" --encoder "$encoder"
}

generate_and_cook first
qa=(--material "$material" --generated-dir first/generated --packed-dir first/packed
    --cooked-dir first/cooked --measure "$measure")
"$forge" validate "${pack_args[@]}" "${qa[@]}" > "$work/qa-before.json"

generate_and_cook repeat
for phase in generated packed cooked; do
  diff -r "$work/first/$phase" "$work/repeat/$phase"
done

mkdir -p "$work/candidate/textures"
cp "$work/first/cooked/textures/"*.dds "$work/candidate/textures/"
"$forge" publish "${pack_args[@]}" --candidate-dir candidate
"$forge" validate "${pack_args[@]}" "${qa[@]}" --published > "$work/qa-after.json"
git -C "$work" status --short --untracked-files=all -- pack
printf 'Scratch pack and QA reports: %s\n' "$work"
```

Both validation reports should contain `"violations": []`. The two runs
should match byte-for-byte, and the only new content files in the scratch
pack should be the three DDS outputs. Forge may leave `.forge-stage/.lock`;
keep it out of Git along with the scratch receipts and QA reports.

### Rollback

With consumers stopped, leave `.forge-pending.json` and `.forge-stage/` in
place after an interruption. Use the `pack_args` from the example (or set them
to the affected pack and checkout):

```sh
"$forge" recover "${pack_args[@]}" --resume
# Or, to restore the recorded baseline for the transaction's files:
"$forge" recover "${pack_args[@]}" --rollback
```

A completed publish has no recovery receipt. Revert the content commit if
committed; otherwise restore the explicitly changed tracked paths with
`git restore --source=HEAD -- <paths>` and remove only the new files listed
in the candidate. For the example, the entire installation is in the
disposable `$work` scratch repository.

## Modify an existing element

1. Start a fresh scratch run. Use `generate --material <material>` and
   `pack --stem <stem>` as above. Resolve the appearance bindings first: a
   shared texture is a shared change. Add distinct registrations and point only
   the target material at them if other materials must keep the old maps.
2. For a targeted DDS cook, copy the target material and its texture
   descriptors into a scratch pack whose `pack.toml` registers just that
   inventory. Preserve the target pack ID and texture basenames. `cook`
   requires inputs for **every** texture it sees. For a full-pack cook, omit
   `--material` and `--stem`, and use the complete inventory instead. Use
   `--authoring-root` on `generate` for an alternate
   [authoring input tree](../../../tools/texture-forge/authoring/) inside the
   chosen checkout. For full-fidelity generation, use the real checkout as
   `--repo-root` and put the scratch pack and run alongside each other under
   an ignored directory, separate from other runs. This keeps the reference
   spec and inputs that resolve relative to the checkout available.
3. Review the albedo and roughness means in `generated/report.json`. Re-pin
   the material's scalar settings in its `appearance` TOML: retain authored
   tuning unless the art change calls for a deliberate scalar edit. Review
   physical properties independently in the element TOML. Rerun the commands
   and both Forge validations after the final edits, followed by the affected
   world checks when the destination is a complete pack.
4. Publish only the selected texture changes from a fresh candidate. Run
   `validate --material <material> --published` against the destination using
   the same generated, packed and cooked directories. Review the resulting
   Git diff for unrelated changes.

## Extend procedural variety

- Put a new procedural family in
  [`pprlib/core.py`](../../../tools/texture-forge/pprlib/core.py): define its
  `MATERIAL_SPECS` entry and wire its renderer through `render_material`.
  Map the albedo stem to the family in `forge/structure.py`. For an alias
  that needs its own diffusion anchors, define it in `NEW_FAMILIES` in
  [`forge/anchors.py`](../../../tools/texture-forge/forge/anchors.py),
  with its base recipe and anchor inputs. A missing procedural recipe falls
  back to `sediment`; diffusion rejects an unmapped recipe.
- To distinguish family members, use their stem-specific seed and structure
  in `forge/structure.py` (`TECHNIQUE` and `vary_structure`). Add an ore
  signature in `SIGNATURE` in
  [`forge/veins.py`](../../../tools/texture-forge/forge/veins.py), or a gem
  shape in [`forge/gems.py`](../../../tools/texture-forge/forge/gems.py).
  Put variant-specific behaviour at the stage that owns it. Keep the
  operations periodic and inspect both related materials and their seams;
  distinguish their structure rather than relying on tint alone.
- Use `--mode procedural` for CPU authoring. For diffusion specify
  `--mode diffusion --model-dir <local-checkpoint>` with pinned weights;
  don't use `--mode cached` or `--no-gpu` as proof of a fresh run. Record
  the seed, resolved weights digest and sample seeds from `generation.json`.
  Repeat into a fresh directory on the same host with the same settings,
  tools and inputs. Compare generated PNGs, packed PNGs and cooked DDS
  byte-for-byte, as in the example. Validation alone checks only one run.

## Diagnose a failed gate

| Diagnostic text | What to check |
| --- | --- |
| `expected exactly schema_version, source, and role` | The descriptor is legacy or has extra fields. Use a final-schema scratch pack. |
| `no registered surface binding for arh_…` | Derive the stem from the albedo source and check the matching surface registration. |
| `missing normal_depth.…` | Supply the stem's depth in the authoring calibration. |
| `missing anchor` or `no diffusion family recipe` | Cached preview has no input, or diffusion cannot resolve the family. Choose the intended mode and fix its inputs. |
| `missing generated file`, `hash does not match this generation run`, or `packed textures belong to a different generation run` | Supply the full inventory for this scratch pack and use inputs and receipts from the same run. |
| `emissive mask is entirely black` | A selected mask has no emitting texels. Inspect the generated emissive plane and the mask selection. |
| `texture_forge_encode is unavailable` | Point `--encoder` or `TEXTURE_FORGE_ENCODER` at the native encoder. |
| `destination does not match its Git baseline` | Review changes to publication paths before retrying; preserve unrelated edits. |
| `pending receipt; run forge recover first` or `unrecognized destination bytes` | Publication is incomplete, or recovery found bytes outside its recorded states. Keep the receipt and staging tree; resolve the unexpected bytes before recovery. |
| `FAIL <gate>` | `validate` exits nonzero and lists violated gates and measurements in the JSON report. Inspect the affected assets before publication. |
