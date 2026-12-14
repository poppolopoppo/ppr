"""Run existing CTests on isolated candidate runtimes without capture instrumentation."""
from pathlib import Path
import re
import shutil
import subprocess
import sys

root = Path("out/build/clang-dev/lib/engine/tests").resolve()
out = Path(sys.argv[1]).resolve()
shader = Path(sys.argv[2]).resolve() / "shaders/grid_particle_prepare.slang"
asset_only = sys.argv[3:] == ["--asset-only"]
volume = sys.argv[3:] == ["--volume"]
core = sys.argv[3:] == ["--core"] or volume
if sys.argv[3:] and not (asset_only or core):
    raise ValueError("expected OUTPUT STAGED_GAME [--asset-only|--core|--volume]")
targets = ("asset",) if asset_only else ("app", "asset")
for suite in targets:
    if (root / suite / "shaders" / shader.name).read_bytes() != (Path("assets/shaders") / shader.name).read_bytes():
        raise ValueError(f"stale {suite} runtime; rebuild engine.tests.{suite} before staging")
out.mkdir(exist_ok=False)
for suite in targets:
    source = root / suite
    target = out / suite
    target.mkdir()
    exe = "engine.tests." + suite
    shutil.copy2(source / exe, target)
    for folder in ("fonts", "lighting", "meshes", "textures", "worldgen", "shaders"):
        if (source / folder).exists():
            shutil.copytree(source / folder, target / folder)
    if core:
        for file in ("grid_tiles.slang", "grid_particle_density.slang"):
            assert (source / "shaders" / file).read_bytes() == (Path("assets/shaders") / file).read_bytes()
            shutil.copy2(shader.with_name(file), target / "shaders")
    else:
        shutil.copy2(shader, target / "shaders")
    if volume:
        from volume_trial import link_volume
        link_volume(Path("out/build/clang-dev").resolve(), target, exe)
    tests = (source / "CTestTestfile.cmake").read_text()
    (target / "CTestTestfile.cmake").write_text(tests.replace(str(source), str(target)))

(out / "CTestTestfile.cmake").write_text("".join(f"subdirs({suite})\n" for suite in targets))
pattern = (r"^engine\.tests\.(app\.(functional_gpu|reconstruction(_gpu_validation)?|"
           r"world_lighting_material(_particles|_gpu_validation)?|particle_coverage_harness)|"
           r"asset\.(gpu_grid_particles|gpu_grid_surface|spatial_grid_gpu(_validation)?|resident_particles_gpu))$")
with (out / "gates.log").open("w") as log:
    subprocess.run(["ctest", "--test-dir", out, "-R", pattern, "-V", "--no-tests=error"],
                   stdout=log, stderr=subprocess.STDOUT, check=True)
report = (out / "gates.log").read_text()
if len(re.findall(r"Test +#.*Passed", report)) != (5 if asset_only else 13):
    raise ValueError("incomplete candidate CTest suite")
if not asset_only and re.findall(r"cross_gt_none=(\d+)", report) != ["0"] * 336:
    raise ValueError("coverage census incomplete or nonzero cross_gt_none")
