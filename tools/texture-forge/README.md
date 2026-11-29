# Texture Forge

Forge generates texture inputs for a PPR pack, packs terrain surface planes,
cooks role-specific DDS mip chains, and measures the results against the
uncompressed inputs. Generation, packing, cooking, and QA use scratch runs.
Publication installs a prepared set of pack-relative changes.

**Current checkout:** All six commands are implemented. The shipped
`assets/worldgen/default` pack still uses the pre-cutover descriptors. Use an
explicit final-schema scratch pack for Forge work until the data cutover lands.

## Install

From the PPR checkout root on Linux:

```sh
python3 -m venv tools/texture-forge/.venv
tools/texture-forge/.venv/bin/python -m pip install -e 'tools/texture-forge[dev]'

cmake --preset clang-dev -B out/build/texture-forge -DPPR_BUILD_TEXTURE_FORGE_ENCODER=ON
cmake --build out/build/texture-forge --target texture_forge_encode texture_forge_mips_tests
```

Use the repository's [build prerequisites](../../AGENTS.md#agent-host-and-platform-support).
On Windows, use the `msvc-dev` preset from the configured developer shell and
the venv's `Scripts\python.exe` and `Scripts\forge.exe`.

For `--mode diffusion`, also install `tools/texture-forge[diffusion]` in the
venv and supply the pinned local SDXL-Turbo checkpoint with `--model-dir`.
`--mode procedural` needs neither model weights nor a GPU. See
[binary discovery](docs/OPERATIONS.md#native-tools) for `cook` and `validate`.

## Commands

| Verb | Purpose |
| --- | --- |
| `forge generate` | Emit PNG inputs, hashes and generation provenance. |
| `forge pack` | Combine AO, roughness, height and emissive inputs into ARH PNGs. |
| `forge cook` | Encode the complete registered inventory into DDS and write `cook.json`. |
| `forge publish` | Install explicit pack changes using a Git baseline and a pending receipt. |
| `forge validate` | Report inventory and quality metrics for scratch or installed DDS. |
| `forge recover` | Resume or roll back an interrupted publication. |

## Worked example: preview one material

Use the test pack's final-schema registrations. Run from the checkout root
after installing the package:

```sh
forge="$PWD/tools/texture-forge/.venv/bin/forge"
mkdir -p tools/texture-forge/output
run=$(mktemp -d tools/texture-forge/output/preview.XXXXXX)
cp -R tools/texture-forge/tests/fixtures/pack "$run/pack"

"$forge" generate --pack-root "$run/pack" --material glow_rock \
  --mode procedural --seed 11 --output-dir "$run/generated"
"$forge" pack --pack-root "$run/pack" --stem stone --generated-dir "$run/generated"
```

Inspect `generated/textures/stone.png`, `generated/textures/stone_n.png` and
`packed/textures/arh_stone.png` under the run. The pack copy stays untouched.

- [Adding a material](docs/ADDING-A-MATERIAL.md): registrations, inputs and review.
- [Operations](docs/OPERATIONS.md): full cook, repeatability, publication and recovery.
- [Imported recipe design](docs/superpowers/specs/2026-11-12-gem-crystal-solids-design.md):
  historical context for gemstone and vein-ore generation. Forge commands above
  are the current pack workflow.
