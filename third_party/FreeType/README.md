# FreeType

Upstream: https://freetype.org/ (source: https://gitlab.freedesktop.org/freetype/freetype)

The ImGui rasterizer evaluation has ended. This notice is retained for prior
evaluation builds. See [Dear ImGui](../DearImGui/README.md) for the current loader.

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
