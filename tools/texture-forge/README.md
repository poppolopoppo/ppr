# Texture Forge

Forge takes authored texture maps, packs terrain surface planes, cooks
role-specific DDS mip chains, and measures the results against the source
maps. Publication installs a prepared set of pack-relative changes. The
shipped `assets/worldgen/default` pack is the default pack root.

## Quick start

After [installing Forge and the native tools](#install), run from the checkout
root with `forge` and the native tools on `PATH`. Arrange the source PNGs as
described in [Cook externally authored maps](docs/OPERATIONS.md#cook-externally-authored-maps).

```sh
run=tools/texture-forge/output/granite
forge import-maps --input-dir "$run/export" --output-dir "$run/imported" --material material_granite
forge pack --generated-dir "$run/imported" --stem granite
forge cook --generated-dir "$run/imported" --material material_granite
forge validate --generated-dir "$run/imported" --material material_granite
```

Material Maker authoring is separate from the cook. `generate` and `all`
require explicit legacy material or background selections when the pack
contains Material Maker imports. Use the sealed export and build workflow
below for Material Maker work.

To inspect installed maps, use `python tools/texture-forge/qa_preview.py`
with the Forge environment active. It reads the registered DDS bindings and
writes one offline HTML file without exporting PNGs. For a smaller preview,
pass `--materials granite,uranium_ore --exact`.

For a pack with a v2 Material Maker provenance receipt, use
`forge audit --pack-root <pack> --lock <sources.lock.json> --out <evidence>`.
It verifies the DDS reached through each recorded material binding, writes an
exact-cohort `preview.html`, and lists unregistered DDS separately. Add
`--source-archive <directory>` to verify graph, export and reference payload
hashes and compare decoded DDS against the locked reference and source maps.

## Material Maker

The Linux exporter uses Material Maker commit
`7d6daae3c74c09720afe4138ce09699ab3591ce1`, the
[CLI patch](material-maker/patches/0001-cli-render-thread.patch), and the
official Godot 4.7.2 Linux x86-64 binary. Check out the pinned commit in an
authoring directory, apply the patch with `git apply`, and import the project
once with `godot --headless --path <project> --editor --quit`. Set
`FORGE_MATERIAL_MAKER_PROJECT` and `FORGE_MATERIAL_MAKER_GODOT` to those
absolute paths. The exporter checks both tool identities and uses a private
Xvfb display and Vulkan ICD (`FORGE_MATERIAL_MAKER_VULKAN_ICD` overrides
the default lavapipe JSON).

```sh
run=out/materials/release
inputs=art/materials/material-maker
forge export-material-maker --lock "$inputs/sources.lock.json" \
  --recipes "$inputs/recipes" --source-archive out/materials/reference-locked/sources \
  --out "$run/exports"
forge build --pack-root assets/worldgen/default --exports "$run/exports" --out "$run"
```

`export.json` identifies the requested recipes, their graph and map hashes,
and which surfaces need a spatial emission mask. `forge build` checks those
records, resolves actual texture registrations, and runs the normal
import/pack/cook/validate pipeline. A complete build stages its DDS and
installed provenance together in `candidate/`. It writes `validation.json`
and issues `qa.json` only if the candidate passes. Use `--recipe` on export
and `--material` on build for targeted work. A targeted build produces
measurements but no publication approval.

## Install

Create the venv once (the quick start assumes it exists):

```sh
python3 -m venv tools/texture-forge/.venv
tools/texture-forge/.venv/bin/python -m pip install -e 'tools/texture-forge[dev]'

cmake --preset clang-dev -B out/build/texture-forge -DPPR_BUILD_TEXTURE_FORGE_ENCODER=ON
cmake --build out/build/texture-forge --target texture_forge_encode texture_forge_mips_tests
```

Use the repository's [build prerequisites](../../AGENTS.md#agent-host-and-platform-support).
On Windows, use the `msvc-dev` preset from the configured developer shell and
the venv's `Scripts\python.exe` and `Scripts\forge.exe`.

For `--mode diffusion`, install `tools/texture-forge[diffusion]` as above and
supply the pinned local SDXL-Turbo checkpoint with `--model-dir`, `PPR_SDXL_TURBO`
or a shared `tools/.models/sdxl-turbo`; `forge all --download` fetches the pinned
snapshot instead. The default `turbo` schedule is 4 steps at guidance 1.0
(CFG off); `--model-profile sdxl-base` samples 24 steps at guidance 4.0.
`--mode procedural` needs neither model weights nor a GPU. See
[operations](docs/OPERATIONS.md) for discovery and the native tools.

## Commands

| Verb | Purpose |
| --- | --- |
| `forge import-maps` | Snapshot authored maps and their hashes for pack and cook. |
| `forge export-material-maker` | Verify sealed graph inputs and render normalized PNG maps with provenance. |
| `forge build` | Cook a Material Maker export in scratch and qualify the exact candidate. |
| `forge all` | Run generate, pack, cook and validate for one scratch run. |
| `forge compare` | Run the same assets under several diffusion schedules and write review images. |
| `forge generate` | Emit PNG inputs, hashes and generation provenance. |
| `forge pack` | Assemble the terrain surface inputs into ARH PNGs. |
| `forge cook` | Encode the complete registered inventory into DDS and write `cook.json`. |
| `forge publish` | Install QA-approved pack changes using a Git baseline and a pending receipt. |
| `forge validate` | Report inventory and quality metrics for scratch or installed DDS. |
| `forge audit` | Verify registered Material Maker DDS against a source lock and installed receipt. |
| `forge recover` | Resume or roll back an interrupted publication. |

To approve a publication, give `forge validate` the destination `--pack-root`,
cook run, and the exact `--candidate-dir` and `--remove` arguments you intend to
publish. It writes a passing approval to `qa.json` in the cook directory (or
`--qa-report`). Pass that file to `forge publish --qa-report` with the same
candidate and removals. Keep the run inputs and measurement executable until
publication completes.

For a granted hash-scoped exception, pass the same `--exception <file.json>`
to candidate `validate` and `publish`. Keep that file inside the checkout
and outside the candidate tree. Forge matches the inventory counts and the
DDS binding and hash of every listed row, and requires a row for each failing
asset and numeric gate. The approval retains the raw violations, records the
exception digest, and becomes stale if the candidate or exception changes.

For the installed-byte check, `forge validate --published --reuse-qa <report>`
can reuse native measurements from a previous validation of the same inputs.
Forge still reads and verifies the installed DDS and reference PNG, checks the
measurer and its arguments (including material roughness), and reruns the gates.
It measures any asset without an exact match. Candidate approval always measures
the candidate.

For an offline diffusion preview, record a fresh run with `--save-raw <dir>`,
then use `generate --mode cached --cache-dir <dir>/preview` with the same seed
and recipe. Cached runs verify the recorded sampler inputs and can run without
the GPU stack. The preview record retains the checkpoint and producer environment.
The recipe includes the pack manifest and its registered material and texture
descriptors, so a retint changes the recipe identity even at the same seed.
Full and targeted runs against the same pack use the same recipe identity.

For material review, `forge compare --play-scale --asset <material> --out <dir>`
shows the cooked DDS at 18 and 37 pixels per period. Repeat `--asset` to place
materials side by side. The default is the installed pack; `--cooked-dir` lets
you review a scratch cook and `--blind` replaces material labels with numbers.

## Authoring

- [Texture-authoring skill](../../.opencode/skills/texture-authoring/SKILL.md):
  how to add or change an element, with a runnable scratch-pack example.
- [Material and element data contract](docs/ADDING-A-MATERIAL.md): who owns
  each fact, what the descriptors contain, and what the cook consumes.
- [Operations](docs/OPERATIONS.md): native tool setup.
- [Provider archive](docs/README.md): historical synthesis research.
