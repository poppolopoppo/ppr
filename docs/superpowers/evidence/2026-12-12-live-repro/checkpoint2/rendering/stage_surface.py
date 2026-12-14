"""Build an isolated instrumented Linux release game from an up-to-date Ninja build."""
from pathlib import Path
import argparse
import shlex
import shutil
import subprocess

here = Path(__file__).resolve().parent
build = Path("out/build/clang-rel").resolve()
game = build / "game"
parser = argparse.ArgumentParser()
parser.add_argument("out", type=Path)
parser.add_argument("--correct", action="store_true")
parser.add_argument("--study", action="store_true")
parser.add_argument("--flat", action="store_true", help="Flat fixture: retain production emitters, remove stairs and lower seed")
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(exist_ok=False)
for name in ("textures", "fonts", "meshes", "worldgen", "lighting"):
    (out / name).symlink_to(game / name, target_is_directory=True)
shutil.copytree(game / "shaders", out / "shaders")


def edit(text, old, new):
    if text.count(old) != 1:
        raise ValueError(old)
    return text.replace(old, new)


shader = out / "shaders/grid_tiles.slang"
s = shader.read_text()
s = edit(s, "ParticleLayerSample particleSurfaceLayerSample(",
         "RWStructuredBuffer<float4> g_stage;\nParticleLayerSample particleSurfaceLayerSample(")
s = edit(s, "float rejected_body_share = 0.0;", """float rejected_body_share = 0.0;
    float depth_loss = 0.0, invalid_loss = 0.0, marker_alpha = 0.0;
    float nearest = 1.0;
    uint owner = 0u;""")
s = edit(s, "const float4 visible = visibleParticlePiece(body, occluder_depth);", """
            const float4 visible = visibleParticlePiece(body, occluder_depth);
            owner = field.m_material;
            nearest = min(nearest, body.m_depth);
            if (!(body.m_depth < occluder_depth)) depth_loss += area;
            else if (!(visible.a > 0.0)) invalid_loss += area;""")
s = edit(s, "float4 visible = visibleParticlePiece(presence, occluder_depth);", """
        float4 visible = visibleParticlePiece(presence, occluder_depth);
        marker_alpha = visible.a;
        if (!(presence.m_depth < occluder_depth)) depth_loss += marker_coverage;""")
s = edit(s, "if (debug) {\n        const float density = particleCoverageFilteredDensity(cell, extent, fraction);", """
    uint count, stride;
    g_stage.GetDimensions(count, stride);
    int2 screen = pixel - crop_origin;
    uint offset = ((uint(screen.y) * uint(extent.x) + uint(screen.x)) * 4u + index) * 4u;
    if (offset + 3u < count) {
        g_stage[offset] = float4(cell, field_index, phase_shift);
        g_stage[offset+1] = float4(contour_coverage, marker_coverage, rejected_body_share, depth_loss);
        g_stage[offset+2] = float4(occluder_depth, nearest, marker_alpha, result.m_color.a);
        g_stage[offset+3] = float4(owner, marker.m_material, invalid_loss, debug_no_shares ? 1 : 0);
    }

    if (debug) {
        const float density = particleCoverageFilteredDensity(cell, extent, fraction);""")
shader.write_text(s)
resolve = out / "shaders/hable_temporal.slang"
s = edit(resolve.read_text(), "RWTexture2D<float4> g_history_next;", """RWTexture2D<float4> g_history_next;
RWStructuredBuffer<float4> g_stage_resolve;
void recordResolve(int2 pixel, float4 value) {
    uint count, stride;
    g_stage_resolve.GetDimensions(count, stride);
    uint offset = uint(pixel.y * g_reconstruction.m_backing_extent.x + pixel.x);
    if (count > 1u && offset < count) g_stage_resolve[offset] = value;
}""")
s = edit(s, "if (!fixed_area && !stable_interface) { return false; }", """
    recordResolve(pixel, float4(fixed_area ? 1 : (stable_interface ? 2 : 3),
        coverage, length(foreground), length(transmitted)));
    if (!fixed_area && !stable_interface) { return false; }""")
s = edit(s, "void reconstructParticleLayers(uint3 id : SV_DispatchThreadID) {", """
void reconstructParticleLayers(uint3 id : SV_DispatchThreadID) {
    if (all(id.xy < uint2(g_reconstruction.m_resolved_extent))) recordResolve(int2(id.xy), float4(0));""")
resolve.write_text(s)
if args.correct:
    prepare = out / "shaders/grid_particle_prepare.slang"
    s = edit(prepare.read_text(), "bool visible(PresentationRow particle) {",
             (here / "interior.slang").read_text() + "\nbool visible(PresentationRow particle) {")
    prepare.write_text(edit(s, "ParticleConicBits conic=particleConicBits(word.angle_bias_stretch);",
                            """if (active && (word.angle_bias_stretch & 0xff0000u) != 0u && interior(id.x)) {
        uint bias = (word.angle_bias_stretch >> 16u) & 255u;
        word.angle_bias_stretch -= min(32u, bias) << 16u;
    }
    ParticleConicBits conic=particleConicBits(word.angle_bias_stretch);"""))

commands = subprocess.check_output(["ninja", "-t", "commands", "app.game"], cwd=build, text=True).splitlines()
link, = [shlex.split(line.split(" && ")[1]) for line in commands if " -o game/app.game " in line]
link[link.index("-o")+1] = str(out / "app.game")
del link[link.index("-Xlinker"):link.index("-Xlinker")+2]
sources = ["Game.Application.cpp", "App.Renderer.GridPass.ParticleSurface.cpp",
           "App.Renderer.ReconstructionPass.cpp", "App.Application.Editor.Resolve.cpp"]
if args.flat:
    sources.append("WorldGen.LightingLab.cpp")
for name in sources:
    cmd, = [shlex.split(line) for line in commands if line.startswith("/usr/bin/clang++ ") and line.endswith("/"+name)]
    source = Path(cmd[-1]).read_text()
    if name == "WorldGen.LightingLab.cpp":
        start = source.index("                const u32 width = index < 3u ? 48u : 24u;")
        end = source.index("                // Keep the basin open:", start)
        assert "centred(52u)" in source[start:end] and "staggered(16u)" in source[start:end]
        assert source.count("repro ? 62u : 2u") == 3 and "basin.m_height + 4u, 32u, 4u" in source
        source = (source[:start] + source[end:]).replace("repro ? 62u : 2u", "2u")
    elif name.startswith("Game"):
        source = edit(source, "float2{260.0f * cell_metres, 72.0f * cell_metres}",
                      "float2{320.0f * cell_metres, 72.0f * cell_metres}")
        source = edit(source, "bool m_repro_capture_pending{};", """bool m_repro_capture_pending{};
        unsigned m_probe_frames{};""")
        source = edit(source, "setPostProcessSettings(m_ui_state.m_post_process, effectivePixelScale_());",
                      """if (m_repro_capture_pending && !m_inspection_capture_requested) {
                const unsigned mode = m_probe_frames / 32u;
                if (mode == 6u) {
                    requestExit();
                    return {};
                }
                m_ui_state.m_msaa_upsampling = mode < 3u;
                setPostProcessSettings(m_ui_state.m_post_process, 1u + mode % 3u);
                if (m_probe_frames % 32u == 24u) {
                    std::ofstream("arm") << m_driver->tickCount() << " " << mode;
                }
                if (m_probe_frames % 32u != 25u || std::filesystem::exists(std::format("done{}", mode))) {
                    ++m_probe_frames;
                }
            } else {
                setPostProcessSettings(m_ui_state.m_post_process, effectivePixelScale_());
            }""")
        source = edit(source, "m_repro_capture_pending = true;", """m_repro_capture_pending = true;
                    const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());
                    m_pan_controller->resetInputState();
                    PPR_RETURN_ERROR_ON_FAIL(Demo, m_pan_controller->setPlaneHeight(220.0f * cell_metres));
                    m_pan_controller->focusOn(float2{320.0f * cell_metres, 72.0f * cell_metres});

                    if (m_driver->tickCount() != *m_repro_ticks) {
                        return std::make_error_code(std::errc::result_out_of_range);
                    }""")
        source = edit(source, "m_inspection_capture_requested = true;\n                    getTimerManager().scheduleAfter(TimeDuration{8.0}",
                      "m_inspection_capture_requested = true;\n                    getTimerManager().scheduleAfter(TimeDuration{120.0}")
    elif "ParticleSurface" in name:
        source = edit(source, "using pP::make_error_code;", """using pP::make_error_code;
    // Non-owning render-lane references, held by the current scene's shader root until submission.
    thread_local rhi::IBuffer *stage_buffer{};
    thread_local rhi::IBuffer *stage_rows{};
    thread_local rhi::IBuffer *stage_conic{};
    thread_local u32 stage_count{};""")
        source = edit(source, "if (m_particle_surface_readback) {", "{")
        source = edit(source, "if (m_particle_surface_preserve_unfiltered_for_test) {", "{")
        source = edit(source, "packed = storage.m_packed;", """packed = storage.m_packed;
            stage_rows = packed;
            stage_count = storage.m_packed_count;
            stage_conic = particle_slot.m_conic.get();""")
        source = edit(source, "const auto shift = static_cast<i32>(particleFootprintShift(scene->m_camera));", """
            rhi::BufferDesc desc{};
            desc.elementSize = 16u;
            desc.size = 16u;
            const auto shift = static_cast<i32>(particleFootprintShift(scene->m_camera));
            const bool capture_phase = signature.m_sample_count != SampleCount::x4 or shift == 3;
            if (capture_phase and not depth_only and std::filesystem::exists("arm") and
                slot.m_width <= 2000u and slot.m_height <= 800u)
                desc.size = 256ull * slot.m_width * slot.m_height;
            desc.usage = static_cast<rhi::BufferUsage>(static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                                                      static_cast<u32>(rhi::BufferUsage::CopySource));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            rhi::ComPtr<rhi::IBuffer> stages{};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, context.m_device.createBuffer(desc, nullptr, stages.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_stage"].setBinding(rhi::Binding(stages.get())));
            if (not depth_only) stage_buffer = stages.get();""")
    elif "ReconstructionPass" in name:
        source = edit(source, "namespace pP {", """namespace pP {
    extern thread_local rhi::IBuffer *stage_buffer;
    thread_local rhi::IBuffer *resolve_buffer{};""")
        source = edit(source, "const std::array particle_textures{", """
            rhi::BufferDesc desc{};
            desc.elementSize = 16u;
            desc.size = 16u;
            if (stage_buffer and stage_buffer->getDesc().size > 16u)
                desc.size = stage_buffer->getDesc().size;
            desc.usage = static_cast<rhi::BufferUsage>(static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                                                      static_cast<u32>(rhi::BufferUsage::CopySource));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            rhi::ComPtr<rhi::IBuffer> stages{};
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, context.m_device.createBuffer(desc, nullptr, stages.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_stage_resolve"].setBinding(rhi::Binding(stages.get())));
            resolve_buffer = stages.get();
            const std::array particle_textures{""")
    else:
        source = edit(source, "import std;", "import std;\nimport engine.shader;")
        source = edit(source, "module;", "module;\n#include <slang.h>")
        source = edit(source, "PPR_DECLARE_LOG_CATEGORY(Editor)", "PPR_DECLARE_LOG_CATEGORY(Editor)\n" + (here / "readback.inc").read_text())
        source = edit(source, "settleResolveStage_(result, before, frame_error, source);", """
        if (!frame_error && stage_buffer && stage_buffer->getDesc().size > 16u) {
            frame_error = dumpStage(m_lane_rhi_service->getDevice(), m_grid_pass->particleSurfaceTargetsForTest(),
                                    m_reconstruction->resolved().m_view->getTexture());
        }
        stage_buffer = nullptr;
        resolve_buffer = nullptr;
        settleResolveStage_(result, before, frame_error, source);""")
    if args.study:
        if name.startswith("Game"):
            source = edit(source, "m_repro_ticks = ticks;", "m_repro_ticks = ticks == 999999u ? 0u : ticks;")
            source = edit(source, "m_driver->setPaused(false);", "m_driver->setPaused(m_repro_capture_pending);")
            source = edit(source, "PPR_RETURN_ERROR_ON_FAIL(Demo, refreshRadialForce_());", """if (m_repro_capture_pending) {
                    m_driver->setPaused(true);
                    m_simulation_anchor = now;
                    return {};
                }

                PPR_RETURN_ERROR_ON_FAIL(Demo, refreshRadialForce_());""")
            source = edit(source, "if (*captured) {\n                        m_inspection_capture_requested = false;", """if (*captured) {
                        if (m_repro_capture_pending) {
                            const auto *const matter = m_driver->liveMatterState();
                            PPR_RETURN_ERROR_ON_FAIL(Demo, writeLiveMatterSnapshot("frozen.pprbasin", *matter));
                        }
                        m_inspection_capture_requested = false;""")
        elif "ParticleSurface" in name:
            source = edit(source, "thread_local u32 stage_count{};", """thread_local u32 stage_count{};
    thread_local rhi::IBuffer *stage_history{};
    thread_local u64 stage_revision{};""")
            source = edit(source, "stage_count = storage.m_packed_count;", """stage_count = storage.m_packed_count;
            stage_history = storage.m_orientation_draw.get();
            stage_revision = storage.m_view.m_terrain_revision;""")
            source = edit(source, "if (not depth_only) stage_buffer = stages.get();", """if (not depth_only) stage_buffer = stages.get();
            if (desc.size > 16u) {
                unsigned t{}, mode{};
                std::ifstream("arm") >> t >> mode;
                std::ofstream camera(std::format("stage{}.camera", mode), std::ios::binary);
                const auto &matrix = scene->m_camera.m_view_projection;
                camera.write(reinterpret_cast<const char *>(&matrix), sizeof(matrix));
                camera.write(reinterpret_cast<const char *>(&stage_revision), sizeof(stage_revision));
                camera.close();
                if (not camera) return std::make_error_code(std::errc::io_error);
            }""")
        elif "Editor.Resolve" in name:
            source = edit(source, "extern thread_local u32 stage_count;", """extern thread_local u32 stage_count;
    extern thread_local rhi::IBuffer *stage_history;""")
            source = edit(source, 'dump(stage_conic, stage_count * 6u, ".conic"));', '''dump(stage_conic, stage_count * 6u, ".conic"));
        PPR_RETURN_ERROR_ON_FAIL(Editor, dump(stage_history, stage_count * 4u, ".history"));''')
    path = out / name
    path.write_text(source)
    obj = cmd[cmd.index("-o")+1]
    target = str(path)+".o"
    if obj in link:
        link[link.index(obj)] = target
    else:
        link.insert(link.index("-o"), target)
    cmd.insert(1, "-I"+str(Path(cmd[-1]).parent))
    cmd[-1] = str(path)
    cmd.extend(["-O1", "-g0"])
    cmd[cmd.index("-o")+1] = target
    cmd[cmd.index("-MF")+1] = target+".d"
    subprocess.run(cmd, cwd=build, check=True)
subprocess.run(link, cwd=build, check=True)
