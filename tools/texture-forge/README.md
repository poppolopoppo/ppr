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
| `forge pack` | Assemble the terrain surface inputs into ARH PNGs. |
| `forge cook` | Encode the complete registered inventory into DDS and write `cook.json`. |
| `forge publish` | Install explicit pack changes using a Git baseline and a pending receipt. |
| `forge validate` | Report inventory and quality metrics for scratch or installed DDS. |
| `forge recover` | Resume or roll back an interrupted publication. |

## Authoring

- [Texture-authoring skill](../../.opencode/skills/texture-authoring/SKILL.md):
  how to add or change an element, with a runnable scratch-pack example.
- [Material and element data contract](docs/ADDING-A-MATERIAL.md): who owns
  each fact, what the descriptors contain, and what the cook consumes.
- [Operations](docs/OPERATIONS.md): native tool setup.
- [Provider archive](docs/README.md): historical synthesis research.
