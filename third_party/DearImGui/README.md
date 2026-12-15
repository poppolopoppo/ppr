# Dear ImGui

Upstream: https://github.com/ocornut/imgui — the pinned tag is on the
repository's `docking` branch

Build route: CPM source, `cmake/external/DearImGui.cmake`:

- `GIT_TAG v1.93.1-docking` — an immutable tag pointing at the docking
  branch release.
- `imgui.base`: static library over `imgui.cpp`, `imgui_demo.cpp`,
  `imgui_draw.cpp`, `imgui_tables.cpp`, `imgui_widgets.cpp`; SYSTEM includes;
  `CXX_MODULE_STD OFF` (CMake 4.4 root-scope `@cmake_cxx_std` synth-target
  workaround shared with the `imgui` module target).
- The atlas uses `stb_truetype` bundled with `imgui_draw.cpp`. The merged-font
  regression checks the linked loader and compares atlas bytes after a density round trip.

## License

MIT (Copyright (c) 2014-2026 Omar Cornut). Keep the notice with redistributed
software.

| File | Bytes | SHA-256 |
|---|---:|---|
| LICENSE.txt | 1104 | f20418b409e53c8c9f4e90917ff395554a60320d4dfbf833da89b339cad8628a |

## Integration scope

- `engine.app` links `imgui.base` (EXTERNAL_SYSTEM_PUBLIC_DEPS) and the
  [module bindings](../imgui-module/README.md) target `imgui` PUBLIC; engine
  code writes `import imgui;` and never `#include <imgui.h>`.
- `engine.app.ui` owns the ImGui integration, including the overlay shader
  embedded in `App.UI.ImGui.cpp`; `game/ui` composes the game-facing panels
  natively with ImGui calls and owns no shader.
- The bindings' access to `ImGuiContext::ErrorCallback` flows through the
  internal-partition binding (`imgui_internal.cppm` implicitly exports the
  `imgui` module).

Version bumps of ImGui change the module binding contract too — keep the
`imgui-module` version in lockstep (both currently `1.93.1`). 1.93.1 removes
symbols obsoleted in 1.90.7/1.90.9 (for example `ImGuiMod_Shortcut`), so a
build against the engine UI is the acceptance check for this pin.
