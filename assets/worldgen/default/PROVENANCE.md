# PPR Frontier asset provenance

The original environment artwork was made procedurally for PPR. No ONI
artwork, textures, code or extracted game data are included. The
[reference shader](../../../docs/oni_v22.slang) and references in the
[worldgen overhaul plan](../../../docs/worldgen-overhaul-plan.md) informed
broad geological themes; they were not generator inputs.

Later terrain art drew on the imported stylized texture experiments. The
[provider archive](../../../tools/texture-forge/docs/README.md) documents
that work; the [import record](../../../tools/texture-forge/IMPORTED_FROM.md)
identifies the original provider files. The pack's Git history retains
earlier art and validation notes.

The [material and element data contract](../../../tools/texture-forge/docs/ADDING-A-MATERIAL.md)
identifies the current owners of asset identity, source paths and appearance.

## Material Maker imports

The [source and cook manifest](material-maker.provenance.json) records the
community materials, their authors and licenses, and the installed texture
hashes. The maps were exported with Material Maker 1.8 and packed with
[Texture Forge](../../../tools/texture-forge/README.md).

The uranium ore albedo, normal, and ARH textures come from
[Kryptonite by Tarox](https://www.materialmaker.org/material?id=998), listed
as [CC0](https://creativecommons.org/publicdomain/zero/1.0/). The installed
DDS files are the original cooked export. The existing material descriptor
still supplies PPR's tint, emission, and particle optics.

## Physical pipe normal correction

The November 2026 correction came from the
[legacy worldgen generator](../../../scripts/Generate-WorldgenAssets.py).
Acceptance covered the pipe normals after offline analytic/export QA and
inspection of both playable-scene door frames. The pack's Git history retains
the source promotion record and evidence paths for that experiment.
