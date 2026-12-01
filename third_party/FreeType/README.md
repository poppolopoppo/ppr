# FreeType

Upstream: https://freetype.org/ (source: https://gitlab.freedesktop.org/freetype/freetype)

Pinned version: **FreeType 2.15.0** (port-version 0), consumed through the
vcpkg registry port `freetype`. The port resolves to registry git-tree
`7ef99797b2d4d2f3c893cdcdfc18c01438fc73c7`, looked up from the repository
baseline `5c8b3700af43c3ea5f3f8ddc864ad5dd5b9f372e` recorded in `vcpkg.json`
(baseline commit date 2026-11-30). The version pin therefore lives in the
existing baseline; no CPM download or moving tag is involved.

## Validation status

The wrapper was last validated against 2.13.3, the version the pinned ImGui
FreeType wrapper was tested against upstream; the wrapper carries an explicit
note about 2.11.0 bitmap/colored-font crashes (not applicable to 2.13.3).
2.15.0 is the newest registry port and is what the baseline now resolves.
Because the feature is opt-in (`msvc-dev-freetype` only, no default or release
preset selects it), this bump has not been re-validated on a Windows host; the
M4 rasterizer evidence must be re-run before the feature is treated as
qualified at 2.15.0. FreeType 3.x (currently unreleased) would be a breaking
API change and is not a candidate.

## License

The port declares `FTL OR GPL-2.0-or-later`; PPR uses the **FTL** (FreeType
Project License). `FTL.TXT` preserves the license file shipped with
2.15.0, unaltered:

| File | Bytes | SHA-256 |
|---|---:|---|
| FTL.TXT | 6743 | 5a5ee54c5001bbad1cdc1a57cc3dd4c42199b2da09d39c7ee41fab002d02967f |

The copy above was retrieved from
`https://raw.githubusercontent.com/freetype/freetype/VER-2-15-0/docs/FTL.TXT`
and its bytes/hash were re-verified on the date this file was added.
`FTL.TXT` itself carries the required credit text ("Portions of this software
are copyright c `<year>` The FreeType Project (www.freetype.org). All rights
reserved."). For 2.15.0 the copyright year range ends in 2026
(`include/freetype/freetype.h` at tag `VER-2-15-0`: "Copyright (C) 1996-2026"),
so the rendered credit is:

> Portions of this software are copyright © 2026 The FreeType Project
> (https://freetype.org). All rights reserved.

Binary redistribution additionally requires a disclaimer in the distribution
documentation stating that the software is based in part on the work of the
FreeType Team (FTL §2, second bullet). Any PPR build that ships a FreeType
binary must carry that disclaimer; no such build ships today.

## Integration scope

- Wired only when `PPR_IMGUI_FREETYPE=ON`: `cmake/external/FreeType.cmake`
  (included from `cmake/Dependencies.cmake`) plus the wrapper registration in
  `cmake/external/DearImGui.cmake`. The only preset that sets it is
  `msvc-dev-freetype`; no default or release preset links this dependency.
- The consumer is the vendored wrapper `misc/freetype/imgui_freetype.cpp` from
  the same pinned ImGui tree (`v1.93.0-docking`) already used by `imgui.base`.
- FreeType assumes **linear** blending upstream. PPR renders the UI in gamma
  space today, so adopting FreeType requires a separate blending/color-space
  decision that is explicitly out of scope here (see
  `.slim/deepwork/imgui-ricing/m4-freetype-evaluation.md`).
