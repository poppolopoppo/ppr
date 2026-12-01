# cmake/external/

## Responsibility

External dependency CMake configuration — CPM source packages, vcpkg manifest mode, and the generated C++20
module bindings for third-party libraries consumed by the engine.

## Design

- **FastNoiseLite** (`FastNoiseLite.cmake`): immutable v1.1.1 source revision, private header-only numeric worldgen dependency. `PatchFastNoiseLite.cmake` verifies the header hash and generates a per-build copy with defined unsigned wraparound arithmetic; licenses and modification notes live in `third_party/FastNoiseLite/`.

- **CPM packages** (`cmake/Dependencies.cmake` + per-lib files): GLFW (`find_package(glfw3)`, SYSTEM includes),
  Mango (upstream `t0rakka/mango` pinned to `3c203ae4` and patched for module linkage by `PatchMangoModuleLinkage.cmake`
  + `MangoModuleLinkage.patch`, vcpkg prefix path + triplet passthrough, AVX/AVX2/SSE2/SSE4, `BUILD_IMPORT3D ON`,
  `BUILD_TESTS OFF` + `BUILD_TOOLS OFF` (Linux bring-up: skip unneeded Mango tests/tools), no examples/OpenGL/Vulkan/shared-libs; ASan adds `/D_ANNOTATE_STL` via `CMAKE_CXX_FLAGS`), rapidhash (interface
  target, pinned `1ae7842`), and SlangRHI (pinned `d47abb1e`, `SLANG_RHI_FETCH_SLANG ON` + `SLANG_RHI_FETCH_SLANG_VERSION 2026.23` with a PPR-selected archive digest, unity build, CPU/D3D11/Optix/CUDA off, `CXX_MODULE_STD OFF`).
- **Mango normalization** (`Mango.cmake`): each concrete `mango*` target (`mango`, `mango-core`, `mango-image`,
  `mango-import3d`, `mango-window`, `mango-opengl`, `mango-vulkan`) sets `CXX_MODULE_STD OFF` locally and strips
  `/MP`, `/arch:AVX*`, `/Ox` (genex-wrapped) plus Clang `-m(avx512|avx|sse|bmi|fma|sha|aes|pclmul|popcnt|f16c|lzcnt)`
  from `INTERFACE_COMPILE_OPTIONS` so their differing flags cannot
  create incompatible std-module synth targets; each target's own `INTERFACE_INCLUDE_DIRECTORIES` are mirrored to
  `INTERFACE_SYSTEM_INCLUDE_DIRECTORIES` (per-target — the include dir is carried PUBLIC by `mango-core` and
  siblings and inherited transitively, so marking only the `mango` umbrella is a no-op). On Linux each mango
  target adds `INTERFACE "-Wl,--no-as-needed,-lstdc++,--as-needed"` — vcpkg builds mango's deps (fmt, …) against
  libstdc++ while PPR links libc++, so the missing DSO is propagated to final links (single `-Wl,` flag because
  the clang driver drops a bare `-lstdc++` under `-stdlib=libc++`; `--no-as-needed` because Ubuntu ld drops the
  DSO otherwise). Other external dependencies use
  only the workarounds their own target structure requires.
- **DearImGui** (`DearImGui.cmake`, `imgui` v1.93.0-docking via CPM): split into `imgui.base` (static lib over
  `imgui*.cpp`, SYSTEM includes, `CXX_MODULE_STD OFF`) and `imgui` (module lib over downloaded
  `imgui.cppm`/`imgui_internal.cppm` "Combined Module" bindings from `stripe2933/imgui-module` v1.93.0 —
  `using`-re-export of `imgui.h`, full `ImGuiContext` for `ErrorCallback`, `IMGUI_HAS_DOCK`-guarded docking
  symbols). Bindings download once (TLS_VERIFY, fatal on failure) into the preset-shared
  `${CMAKE_BINARY_DIR}/../imgui_module_bindings` so a single physical `export module imgui;` exists — multiple
  per-preset copies make CLion report "Module 'imgui' is ambiguous".
- **CMake 4.4 workaround**: both `imgui.base` and `imgui` pin `CXX_MODULE_STD OFF` (root-scope `include()`d
  targets reference the synthetic `@cmake_cxx_std.lib` as a bare `@`-name on link lines; MSVC parses the
  leading `@` as response-file syntax and every link fails with LNK2001 on std-module inline definitions).
  Re-test when changing CMake under the [build-system](../../.opencode/skills/build-system/SKILL.md) procedure. `imgui` additionally carries PUBLIC
  `$<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-c++98-compat-extra-semi>` — the upstream-generated `imgui.cppm`
  has an extra `;` after a member body that clang promotes under project `-Werror`; PUBLIC (not PRIVATE) so
  the suppression reaches the `imgui@synth_*` BMI compiles of importers.
- **vcpkg** (`cmake/VCPkg.cmake` + `vcpkg.json`): when `VCPKG_ROOT` is set (or the `vcpkg` preset toolchain),
  manifest-mode deps (fmt, zlib, libdeflate, zstd, lcms, simdjson, glfw3, …) resolve from
  `VCPKG_INSTALLED_DIR` on `CMAKE_PREFIX_PATH`; otherwise CPM fetches from GitHub.
- **Survey entries** (`third_party/<Library>/README.md`): upstream, exact pin, why that version, preserved
  license notice (+ bytes/SHA-256), and integration scope for every declared dependency; the front matter and
  index live in `third_party/README.md`. Update an entry together with its pin or route change.

## Flow

1. Configure with/without `VCPKG_ROOT` → toolchain + triplet selection.
2. CPM fetches sources (or vcpkg supplies installed trees); ImGui module bindings download once into the shared
  dir.
3. `imgui.base` builds static; `imgui` builds the two module units and links `imgui.base` PUBLIC.
4. Engine targets link via `setup_ppr_project` (`engine.app` links `imgui.base` PUBLIC + `imgui` PUBLIC).

## Integration

- Root `CMakeLists.txt` includes `VCPkg` then `Dependencies`; `engine.rhi` consumes `slang-rhi`/`slang`,
  `engine.math`/`engine.app` consume `mango`, `engine.app` consumes `glfw` + `imgui`, `engine.core` consumes
  `rapidhash`.
- Engine code writes `import imgui;` (never `#include <imgui.h>`) — resolved through the PUBLIC `imgui` link.

## Key Files

- `cmake/Dependencies.cmake` — package list (GLFW, Mango, rapidhash, SlangRHI, DearImGui).
- `DearImGui.cmake` — `imgui.base` static + `imgui` module, shared bindings cache, `CXX_MODULE_STD OFF`.
- `SlangRHI.cmake` — Slang-RHI CPM, unity build, `CXX_MODULE_STD OFF`.
- `PatchSlangRhiSurface.cmake` — hash-checked private Vulkan surface source copy,
  preserving outdated-swapchain status for renderer recovery without mutating CPM.
- `PatchSlangRhiMsaa.cmake` — enabled recipe awaiting validation: hash-checked complete
  public-header overlay and Vulkan device copy for standard indexed 4x sample
  admission and scoped pre-creation sampled-attachment/storage allocation queries.
  The appended `independent-blend-enabled` capability is positive evidence only
  for a self-created Vulkan device whose exact enabled base-feature structure
  has `independentBlend`; imported devices and other backends do not advertise it.
  Native reactive MRT producers and temporal2x admission require this evidence
  before changing their program/pipeline state; legacy one-target paths do not.
  Its Vulkan-only command overlay also fixes dynamic-rendering color resolves:
  the single `resolveView` transition uses `RenderTarget`, matching the existing
  `COLOR_ATTACHMENT_OPTIMAL` resolve layout/stage/access. Explicit resolve/transfer
  state mappings and D3D are unchanged. The clean pinned command source is
  normalized/hash-checked (`767b7611…ab741`), its one anchor and one target source
  registration are required, and CPM sources remain untouched. An already/partly
  patched source fails the clean-input guard. Reconfigure regenerates from the
  clean pin via `configure_file(COPYONLY)`; identical generated output preserves
  its timestamp, and the recipe's global include guard prevents duplicate apply
  within one configure. Native configure/Core/resolve execution is still required.
  See `third_party/SlangRHI/README.md` for exact scope and pending integration.
- `PatchSlangRhiTextureOom.cmake` — hash-checked Vulkan
  `src/vulkan/vk-texture.cpp` and D3D12 `src/d3d12/d3d12-resource.cpp` copies that
  preserve `VK_ERROR_OUT_OF_DEVICE_MEMORY`/`VK_ERROR_OUT_OF_HOST_MEMORY` and
  `E_OUTOFMEMORY` as `SLANG_E_OUT_OF_MEMORY` at placed-image create/bind and at
  allocator/committed-resource creation. Ordinary committed Vulkan textures now go
  through upstream's VMA allocator, which already maps those results, so those two
  replacements were retired with the VMA migration. Other failures and diagnostics
  are unchanged. Exactly one registered replacement per enabled backend composes
  after the MSAA Vulkan device/command overlays; CPM sources remain untouched.
  D3D12 anchor/runtime qualification awaits a Windows host.
- `GLFW.cmake` / `Mango.cmake` / `rapidhash.cmake` — per-dependency fetch/link settings.
- `PatchMangoModuleLinkage.cmake` / `MangoModuleLinkage.patch` — hash-keyed, fail-closed linkage patch applied to the
  upstream Mango checkout (replaces the former fork).
- `vcpkg.json` — manifest (fmt, zlib, libdeflate, zstd, lcms, glfw, …).
`FastNoiseLite.cmake` pins Auburn/FastNoiseLite v1.1.1 at immutable commit `7ccfbc16eb1c932568f177d63a9ba51d89bbe516` via CPM. Its SYSTEM interface include target `ppr.fast_noise_lite` is a PRIVATE dependency of `engine.sim`. The upstream header is included only by `Sim.WorldGen.Noise.cpp`. License notices and provenance are retained in `third_party/FastNoiseLite/`.
