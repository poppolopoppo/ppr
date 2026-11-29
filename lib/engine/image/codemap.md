# Engine image

`engine.image` owns CPU-side image formats and storage. GPU formats and
uploads belong to `engine.app`; Mango is a private dependency of `engine.image`.

## Partitions

- `Image.Texture` defines the schema-1 `TextureDescriptor` (`source`, `role`,
  `schema_version`). Its definition-only catalogue validates the descriptor and
  canonical pack containment without reading the texture file. Roles select
  BC7 sRGB (`colour`), BC5 UNORM (`normal`), or BC7 UNORM (`surface`).
- `Image.Preparation` implements `TextureProcessor` for
  `asset::PreparationRequest`. Preflight charges the complete source file to
  the input budget. Workers map, hash, and inspect DDS first; the request
  admits only the payload against the output budget, in original item order.
  Admitted workers copy the intact chain and release the mapping. Binary
  sources must remain stable until a request drains.
- `Image.Decode` inspects canonical DX10 DDS headers and copies the full
  compressed chain into one owned buffer with tight subviews. The separate
  standalone `decodeToRgba8` API still decodes supported PNG, JPEG, DDS and
  KTX2 inputs through Mango, with usage-specific sRGB handling and optional
  vertical flip.
- `Image.Mips` validates owned tight RGBA8 or block layout and supplies
  `mipExtentAt`. It accepts partial chains for generic consumers; the named
  DDS inspector requires the full chain through 1×1.
- `Image.Types` defines `ImageAsset`, the native formats, block geometry and
  pitch helpers, image limits, and the image error category.

`Image.cppm` re-exports the partitions. `CMakeLists.txt` registers their
interfaces and implementation sources.
