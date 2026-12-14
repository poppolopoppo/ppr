"""Build an isolated P1 version of the Linux coverage fixture, then render frozen rows."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

root = Path.cwd()
build = root / "out/build/clang-dev"
source = root / "lib/engine/tests/app/App.WorldLighting.Material.Tests.cpp"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)


def compile_probe():
    text = source.read_text()
    start = text.index("const u32 scene_sample_quality", text.index("runDensityCohort("))
    stop = text.index("return results;", start)
    probe = text[start:stop]
    for old, new in [
        ("fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality", "0u"),
        ('make_color_target(4u, "grid particle density scene colour 4x")', 'make_color_target(1u, "P1")'),
        ('make_color_target(1u, "grid particle density scene resolve 1x")', "scene_color"),
        ("depth_description.type = rhi::TextureType::Texture2DMS;", "depth_description.type = rhi::TextureType::Texture2D;"),
        ("depth_description.sampleCount = 4u;", "depth_description.sampleCount = 1u;"),
        ("getDesc().sampleCount == 4u", "getDesc().sampleCount == 1u"),
        ("color_attachment.resolveTarget = scene_resolve_view.get();", "color_attachment.resolveTarget = nullptr;"),
    ]:
        assert old in probe, old
        probe = probe.replace(old, new)
    text = text[:start] + probe + text[stop:]
    at = text.index("        struct ScaleSpec", text.index("PPR_UNIT_TEST (particle_coverage_frozen_row_harness)"))
    text = text[:at] + r'''
        if (std::getenv("CP2_P1") != nullptr) {
            for (const std::string_view stem : {"lab_water", "lab_magma"}) {
                for (const u32 tick : {90u, 180u, 360u, 660u, 3480u}) {
                    if ((tick == 90u or tick == 360u) and not std::getenv("CP2_ALL_TICKS"))
                        continue;
                    const auto name = std::format("{}_tick_{:04}", stem, tick);
                    const auto basin = loadFrozenBasinSnapshot(name + ".pprbasin");
                    PPR_TEST_ASSERT(basin.m_header.m_tick == tick and basin.m_rows.size() == 3072u);
                    std::vector<DensityParticleSpec> particles;
                    std::vector<std::pair<double,double>> points;
                    for (const auto &row : basin.m_rows) {
                        const double x = double(row.m_position_x) - (stem == "lab_water" ? 155.0 : 275.0);
                        const double y = double(row.m_position_y) - 34.0;
                        PPR_TEST_ASSERT(row.m_enabled > 0.5f and row.m_material == 0.0f);
                        points.emplace_back(x,y);
                        particles.push_back({.m_x_m=x,.m_y_m=y,.m_radius_m=std::sqrt(double(row.m_volume)/kPi),
                            .m_material=1u,.m_displacement_x=row.m_displacement_x,.m_displacement_y=row.m_displacement_y});
                    }

                    const auto rois = computeBasinRois(points);
                    const auto cohort = coverageCohort(std::move(particles), 1u, false, 640u, 360u, 96.0f, int2{1280,720}, 0.0, 0.0);
                    const auto frames = runDensityCohort(fixture, cohort, 1u, false, nullptr, false);
                    PPR_TEST_ASSERT(frames.size() == 1u);
                    const auto &frame = frames.front();
                    const auto decoded = decodeCoverageFrame(frame, rois, 0.0, 0.0, 96.0, 54.0);
                    PPR_TEST_ASSERT(frame.m_raster == 640u + 2u*u32(frame.m_crop_origin.x));
                    PPR_TEST_ASSERT(frame.m_height == 360u + 2u*u32(frame.m_crop_origin.y));
                    std::ofstream dump{name + ".rgba", std::ios::binary};
                    for (u32 y = 0u; y < 360u; ++y) {
                        const auto offset = ((y + u32(frame.m_crop_origin.y))*frame.m_raster + u32(frame.m_crop_origin.x))*4u;
                        dump.write(reinterpret_cast<const char*>(frame.m_composite.data()+offset),640*4*sizeof(float));
                    }
                    dump.flush();
                    PPR_TEST_ASSERT(dump.good());

                    for (u32 i=0u;i<3u;++i) {
                        const auto &roi = decoded.m_rois[i];
                        std::println("P1 {} hash={:016x} roi={} pixels={} near={} gt_zero={} le_zero={}",
                            name,basin.m_content_hash,i,roi.m_samples,roi.m_near_theta,roi.m_cross[1][2],roi.m_cross[0][2]);
                    }
                }
            }
            return;
        }
''' + text[at:]
    (out / source.name).write_text(text)
    commands = subprocess.check_output(["ninja", "-t", "commands", "engine.tests.app"], cwd=build, text=True).splitlines()
    cc = shlex.split(next(c for c in commands if c.startswith("/usr/bin/clang++") and str(source) in c))
    obj = cc[cc.index("-o") + 1]
    cc[cc.index("-o") + 1] = str(out / "p1.o")
    cc[cc.index("-MF") + 1] = str(out / "p1.d")
    cc[-1] = str(out / source.name)
    subprocess.run(cc, cwd=build, check=True)
    link = shlex.split(next(c for c in commands if " -o lib/engine/tests/app/engine.tests.app " in c).split(" && ")[1])
    link[link.index(obj)] = str(out / "p1.o")
    link[link.index("-o") + 1] = str(out / "p1")
    link = ["--dependency-file=" + str(out / "p1.dep") if t.startswith("--dependency-file=") else t for t in link]
    subprocess.run(link, cwd=build, check=True)


if not (out / "p1").exists() or (out / "p1").stat().st_mtime < max(source.stat().st_mtime, Path(__file__).stat().st_mtime):
    compile_probe()
for rows in map(Path, sys.argv[2:]):
    for mode in ("native", "isotropic", "settled"):
        run = out / (rows.name + "-" + mode)
        run.mkdir(exist_ok=True)
        shutil.copytree(build / "lib/engine/tests/app/lighting", run / "lighting", dirs_exist_ok=True)
        shutil.copytree(root / "assets/shaders", run / "shaders", dirs_exist_ok=True)
        if mode != "native":
            path = run / "shaders/grid_particle_prepare.slang"
            code = path.read_text()
            slew = 0 if mode == "isotropic" else 255
            assert "kOrientationAmplitudeSlew = 32;" in code
            path.write_text(code.replace("kOrientationAmplitudeSlew = 32;", f"kOrientationAmplitudeSlew = {slew};"))
        snapshots = run / "particle_basin_snapshots"
        if not snapshots.exists():
            snapshots.symlink_to(rows.resolve(), target_is_directory=True)
        env = dict(os.environ, CP2_P1="1", VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING="1",
                   LD_PRELOAD="libX11.so.6", UBSAN_OPTIONS="halt_on_error=1",
                   LSAN_OPTIONS=f"suppressions={root}/cmake/sanitizers/nvidia.lsan.supp")
        with (run / "run.log").open("w") as log:
            result = subprocess.run([out / "p1", "--run-test", "app/world_lighting_material/particle_coverage_frozen_row_harness",
                                     "--watchdog-timeout", "0"], cwd=run, env=env, stdout=log, stderr=subprocess.STDOUT)
        print(run, result.returncode, flush=True)
        if result.returncode:
            print((run / "run.log").read_text()[:1500])
            sys.exit(1)
