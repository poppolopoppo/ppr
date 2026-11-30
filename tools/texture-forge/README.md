# Texture Forge

Forge generates texture inputs for a PPR pack, packs terrain surface planes,
cooks role-specific DDS mip chains, and measures the results against the
uncompressed inputs. Generation, packing, cooking, and QA use scratch runs.
Publication installs a prepared set of pack-relative changes.

All seven commands are implemented; the shipped `assets/worldgen/default` pack
uses the final-schema descriptors, so it is the default `forge all` pack root.

## Quick start

From the PPR checkout root on Linux:

```sh
tools/texture-forge/.venv/bin/python -m pip install -e 'tools/texture-forge[dev,diffusion]'
tools/texture-forge/.venv/bin/forge all --out tools/texture-forge/output/run-r1
```

`forge all` runs `generate` -> `pack` -> `cook` -> `validate` into
`<out>/generated`, `<out>/packed` and `<out>/cooked`, discovers the encoder,
measurer and model, and exits with the validation gate. Add `--material` (repeatable)
for one material, or `--download` to fetch the pinned SDXL-Turbo snapshot.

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
| `forge all` | Run generate, pack, cook and validate for one scratch run. |
| `forge compare` | Run the same assets under several diffusion schedules and write review images. |
| `forge generate` | Emit PNG inputs, hashes and generation provenance. |
| `forge pack` | Assemble the terrain surface inputs into ARH PNGs. |
| `forge cook` | Encode the complete registered inventory into DDS and write `cook.json`. |
| `forge publish` | Install QA-approved pack changes using a Git baseline and a pending receipt. |
| `forge validate` | Report inventory and quality metrics for scratch or installed DDS. |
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
