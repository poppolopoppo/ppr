add_library(engine.app)

# PNG IDAT payloads use zlib's deflate wrapper directly (the same vendored
# dependency Mango's image codecs already build against).
find_package(ZLIB REQUIRED)

target_sources(engine.app
        PUBLIC
        FILE_SET CXX_MODULES FILES

        App.cppm
        App.Application.cppm
        App.Application.Editor.cppm
        App.Display.cppm
        App.Display.Settings.cppm
        App.Image.Png.cppm
        App.Startup.Settings.cppm

        frame/App.Frame.Packet.cppm
        frame/App.Frame.PictureSource.cppm
        frame/App.Frame.RenderLane.cppm

        input/App.Input.Action.cppm
        input/App.Input.Batch.cppm
        input/App.Input.Device.cppm
        input/App.Input.FilteredAnalog.cppm
        input/App.Input.Key.cppm
        input/App.Input.Listener.cppm
        input/App.Input.Routing.cppm

        platform/App.Platform.cppm
        platform/glfw/App.Platform.Glfw.cppm
        platform/glfw/App.Platform.Glfw.Input.cppm
        platform/glfw/App.Platform.Glfw.Player.cppm
        platform/glfw/App.Platform.Glfw.Window.cppm

        player/App.Player.cppm
        player/App.Player.Graph.cppm

        renderer/App.Renderer.cppm
        renderer/App.Renderer.FrameFence.cppm
        renderer/App.Renderer.GpuCaches.cppm
        renderer/App.Renderer.GridPass.cppm
        renderer/App.Renderer.PostProcessPass.cppm
        renderer/App.Renderer.Presentation.cppm
        renderer/App.Renderer.ReconstructionPass.cppm
        renderer/App.Renderer.TrianglePass.cppm
        renderer/App.Renderer.Types.cppm
        renderer/App.Renderer.WorldLighting.cppm
        renderer/App.Renderer.WorldLightingPass.cppm

        scene/App.Scene.Camera.cppm
        scene/App.Scene.Camera.Controller.cppm

        service/App.Service.Client.cppm
        service/App.Service.Input.cppm
        service/App.Service.Player.cppm
        service/App.Service.UI.cppm
        service/App.Service.Window.cppm

        ui/App.UI.ImGui.cppm
        ui/widgets/App.UI.Widgets.Display.cppm
        ui/widgets/App.UI.Widgets.Performance.cppm

        window/App.Window.Handle.cppm
        window/App.Window.Monitor.cppm
        window/App.Window.Viewport.cppm

        PRIVATE

        App.Application.cpp
        App.Application.Editor.cpp
        App.Application.Editor.Execute.cpp
        App.Application.Editor.Present.cpp
        App.Application.Editor.Resolve.cpp
        App.Application.Editor.Scene.cpp
        App.Application.Editor.Trace.cpp
        App.Display.cpp
        App.Display.Settings.cpp
        App.Image.Png.cpp
        App.Startup.Settings.cpp
        App.TemplateInstantiations.cpp

        frame/App.Frame.Packet.cpp
        frame/App.Frame.PictureSource.cpp
        frame/App.Frame.RenderLane.cpp

        input/App.Input.Action.cpp
        input/App.Input.Batch.cpp
        input/App.Input.Device.cpp
        input/App.Input.FilteredAnalog.cpp
        input/App.Input.Key.cpp
        input/App.Input.Listener.cpp
        input/App.Input.Routing.cpp

        platform/glfw/App.Platform.Glfw.include.hpp
        platform/glfw/App.Platform.Glfw.cpp
        platform/glfw/App.Platform.Glfw.Input.cpp
        platform/glfw/App.Platform.Glfw.Player.cpp
        platform/glfw/App.Platform.Glfw.Window.cpp

        player/App.Player.cpp
        player/App.Player.Graph.cpp

        renderer/App.Renderer.cpp
        renderer/App.Renderer.FrameFence.cpp
        renderer/App.Renderer.GpuCaches.cpp
        renderer/App.Renderer.GridPass.cpp
        renderer/App.Renderer.GridPass.Particles.cpp
        renderer/App.Renderer.GridPass.ParticleSurface.cpp
        renderer/App.Renderer.GridPass.Slab.cpp
        renderer/App.Renderer.PostProcessPass.cpp
        renderer/App.Renderer.Presentation.cpp
        renderer/App.Renderer.ReconstructionPass.cpp
        renderer/App.Renderer.TrianglePass.cpp
        renderer/App.Renderer.WorldLighting.cpp
        renderer/App.Renderer.WorldLightingPass.cpp
        renderer/App.Renderer.WorldLightingPass.Projection.cpp
        renderer/App.Renderer.WorldLightingPass.Transport.cpp

        scene/App.Scene.Camera.cpp
        scene/App.Scene.Camera.Controller.cpp

        ui/App.UI.ImGui.cpp
        ui/widgets/App.UI.Widgets.Display.cpp
        ui/widgets/App.UI.Widgets.Performance.cpp

        window/App.Window.Handle.cpp
        window/App.Window.Monitor.cpp
        window/App.Window.Viewport.cpp
)

setup_ppr_project(engine.app
        INTERNAL_PUBLIC_DEPS engine.core engine.math engine.shader engine.rhi engine.image engine.mesh
        EXTERNAL_SYSTEM_PRIVATE_DEPS glfw mango ZLIB::ZLIB
        EXTERNAL_SYSTEM_PUBLIC_DEPS imgui.base
)

# `import imgui;` must be resolvable from every engine.app importer.
target_link_libraries(engine.app PUBLIC imgui)
