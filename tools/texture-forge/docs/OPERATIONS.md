# Texture Forge operations

Install Forge using the [quick start](../README.md#quick-start). For the pack
workflow, targeted recooks, reproducibility checks and publication recovery,
use the [texture-authoring skill](../../../.opencode/skills/texture-authoring/SKILL.md).
For pack data and generated inputs, see the [material and element contract](ADDING-A-MATERIAL.md).

## One-shot run

```sh
tools/texture-forge/.venv/bin/python -m pip install -e 'tools/texture-forge[dev,diffusion]'
tools/texture-forge/.venv/bin/forge all --out tools/texture-forge/output/run-r1
```

`forge all` writes `<out>/generated`, `<out>/packed` and `<out>/cooked` and runs
the same verbs in place, printing one line of wall time per stage, an inventory
summary and the gate result. Its exit code is `validate`'s. Options:
`--out` (required), repeatable `--material`, `--seed` (11), `--mode`
(`diffusion`), `--download`, `--encoder`, `--measure`, `--model-dir`,
`--pack-root` (default `assets/worldgen/default`), `--cache-dir`,
`--background-feather` and `--repo-root`.

Everything else is discovered in this order, one source per thing:

| Thing | Order |
|---|---|
| model dir | `--model-dir` -> `PPR_SDXL_TURBO` -> `tools/.models/sdxl-turbo` -> `/home/bek/Projects/textures/.models/sdxl-turbo` if it holds `model_index.json` |
| encoder | `--encoder` -> `TEXTURE_FORGE_ENCODER` -> newest `out/build/*/tools/texture-forge/encode/texture_forge_encode` |
| measurer | `--measure` -> `TEXTURE_FORGE_MEASURE` -> newest `out/build/*/tools/texture-forge/encode/texture_forge_mips_tests` |
| pack root | `--pack-root` -> `assets/worldgen/default` |
| interpreter | the running interpreter; without `torch` it re-execs under `PPR_FORGE_PYTHON`, else fails with the venv bootstrap |

A missing tool prints the cmake command that builds it; a missing model prints
the `--download` hint. `--download` fetches `stabilityai/sdxl-turbo` at the
pinned revision with `huggingface_hub.snapshot_download` (JSON, tokenizer,
scheduler and `*.fp16.safetensors` files), verifies the four components against
their pinned SHA-256 and records the revision in the generation record.

## Native tools

For `cook`, put `texture_forge_encode` on `PATH`, set
`TEXTURE_FORGE_ENCODER` to its absolute path, or pass `--encoder /path/to/binary`.
For `validate`, use `texture_forge_mips_tests` on `PATH`,
`TEXTURE_FORGE_MEASURE`, or `--measure /path/to/binary`. Use both from the same
opt-in build. From the checkout root:

```sh
bin="$PWD/out/build/texture-forge/tools/texture-forge/encode"
export TEXTURE_FORGE_ENCODER="$bin/texture_forge_encode"
export TEXTURE_FORGE_MEASURE="$bin/texture_forge_mips_tests"
"$TEXTURE_FORGE_ENCODER" --version
```
