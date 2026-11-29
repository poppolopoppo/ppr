# Texture Forge operations

Install Forge using the [quick start](../README.md#install). For the pack
workflow, targeted recooks, reproducibility checks and publication recovery,
use the [texture-authoring skill](../../../.opencode/skills/texture-authoring/SKILL.md).
For pack data and generated inputs, see the [material and element contract](ADDING-A-MATERIAL.md).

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
