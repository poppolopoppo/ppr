# Mango

Upstream: https://github.com/t0rakka/mango

Build route: CPM source build from upstream at the immutable commit below,
patched in place by `cmake/external/PatchMangoModuleLinkage.cmake` with
`cmake/external/MangoModuleLinkage.patch`.

- commit: `3c203ae44de9e6b1b84a876fd58ed3a00cc34dd4` (2026-10-29, upstream
  `main`; `git describe` reports `v3.0.0-244-g3c203ae4`).

## Why a local patch instead of a fork

Mango declares header-only API at namespace scope with literal `static`
(`include/mango/core/bits.hpp`, `print.hpp`, `math/vector.hpp`, `math/native.hpp`,
`simd/simd.hpp`, `image/color.hpp`, `image/compression.hpp`,
`filesystem/hbs.hpp`, `math/spline.hpp`). Internal linkage makes those entities
unexportable from `engine.math`'s module interface, which PPR needs so
`namespace pP` can re-export `mango::math` and call `constexpr` helpers such as
`convert`/`truncate` from its own interfaces. Upstream has no switch for this,
so PPR previously consumed a fork whose first commit only changed linkage
(`static` removed; `inline` added where a variable definition needs it). That
fork is no longer used: the same change is now a checked-in patch applied at
configure time, and the fork's second commit (an opt-in print handler that PPR
does not call) is deliberately not adopted.

The patch changes only linkage specifiers — no body, value, or algorithm. It is
applied only to a checkout that matches the reviewed upstream pin, or accepted
as a no-op when already applied; any other state aborts the configure instead
of guessing. The CPM source-cache key is derived from the pin and the patch
hash, so a changed recipe never reuses a checkout patched by an older one.
Upstream already contains the MikkTSpace tangent-regeneration path used by
`engine.mesh` at this pin; it is not fork-only behavior.

## License

Mango is under a zlib-style license (commercial use, alteration and
redistribution permitted; altered source must be plainly marked; the notice
must not be removed):

- `LICENSE` preserves upstream's `license` file at the pinned revision
  (Copyright (c) 2012-2026 Twilight Finland 3D Oy Ltd).

| File | Bytes | SHA-256 |
|---|---:|---|
| LICENSE | 898 | 2a0cce56077820bde700ab6acb61de07be3a2c6ff94b962b56185f442f95d48c |

`THIRD-PARTY-LICENSES.txt` preserves `docs/text/licenses.txt` from the same
tree (34,409 bytes,
`1434be594dde128f856766c8892a4c5e1689d1a6e8e5f339558a1019547cf7b5`): Mango
bundles code under other notices (concurrentqueue BSD, zstd BSD, lzav, lzfse,
inflatelib, zpng, unrar, among others). PPR builds Mango statically, so
bundled code compiled into `mango*` libraries ends up inside PPR binaries;
keep this consolidated notice with any redistribution. Which entries actually
ship depends on the configured Mango backends (`BUILD_IMPORT3D ON` here;
OpenGL, Vulkan, examples, tests, tools off) — the directory-level lodepng
notice is example-only and is not built.

## Integration scope

- `engine.math`: re-exports `mango::math` into `namespace pP` as a single C++20
  module (`Math.cppm`, `EXTERNAL_SYSTEM_PRIVATE_DEPS mango`); projection
  helpers in `engine.rhi` build on mango's `orthoD3D`/`perspectiveD3D`.
- `engine.image`: PNG/JPG/KTX2/DDS decode through `mango-image`
  (`EXTERNAL_SYSTEM_PRIVATE_DEPS mango-image`); one decoder per job, Mango
  headers never exported through the module interface.
- `engine.mesh`: static glTF/GLB import through `mango-import3d`
  (`EXTERNAL_SYSTEM_PRIVATE_DEPS mango-import3d`), with PPR-side GLB-embed
  resolution (`resolveGlbEmbeds`) because raw mango blob views dangle.
- Flag hygiene in `cmake/external/Mango.cmake`: strips `/MP`, `/arch:AVX*`,
  `/Ox`, and the Clang `-m(avx512|avx|sse|bmi|fma|sha|aes|pclmul|popcnt|f16c|lzcnt)`
  switches from every `mango*` target's
  `INTERFACE_COMPILE_OPTIONS` (they would fork std-module synth targets and
  mismatch BMIs), sets `CXX_MODULE_STD OFF`, and mirrors each target's own
  include dir to `INTERFACE_SYSTEM_INCLUDE_DIRECTORIES`; ASan/EnC builds inject
  `/D_ANNOTATE_STL` via `CMAKE_CXX_FLAGS`.
- Build options: `ENABLE_AVX/AVX2/SSE2/SSE4 ON`, `BUILD_OPENGL/VULKAN OFF`,
  `BUILD_IMPORT3D ON`, `BUILD_EXAMPLES/TESTS/TOOLS/SHARED_LIBS OFF`. Mango's
  vcpkg-provided dependencies (fmt, zlib, libdeflate, zstd, lcms2, simdjson)
  get the dev triplet + prefix path passthrough.

Mango exceptions crossing PPR boundaries are translated (`import_failed`,
`invalid_argument`, and so on) by `engine.mesh`/`engine.image`; mango output
chatter is silenced once per-process by `engine.mesh` (Error and above stay
visible).
