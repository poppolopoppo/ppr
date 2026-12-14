"""Use separate staged shaders; each run varies water and magma independently."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
from reference import stage_reference

root = Path.cwd()
exe = root / "out/build/clang-dev/lib/engine/tests/app/engine.tests.app"
out = Path(sys.argv[1]).resolve()
env = dict(os.environ, VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING="1",
           LD_PRELOAD="libX11.so.6", UBSAN_OPTIONS="halt_on_error=1",
           LSAN_OPTIONS=f"suppressions={root}/cmake/sanitizers/nvidia.lsan.supp")
for name in sys.argv[2:]:
    constant = name.startswith("fixed-")
    water, onset, magma, *override = name.removeprefix("fixed-").split("_")
    magma_onset = override[0] if override else "0.00225"
    run = out / name
    run.mkdir(parents=True, exist_ok=True)
    shutil.copytree(root / "assets/shaders", run / "shaders", dirs_exist_ok=True)
    stage_reference(run, True)
    path = run / "shaders/pbmpm/solver.slang"
    text = path.read_text()
    start = text.index("static const float onset = 0.00225;")
    end = text.index("smoothstep(onset", start)
    control = f"""bool reversing = particleProperties(row).liquidViscosity > 1.0;
                float onset = reversing ? {magma_onset} : {onset};
                float blend = (reversing ? {magma} : {water}) * """
    if constant:
        assert water == magma
        control = f"""static const float onset = {onset};
                float blend = {water} * """
    path.write_text(text[:start] + control + text[end:])
    with (run / "run.log").open("w") as log:
        result = subprocess.run([exe, "--run-test", "app/matter_gpu/liquid_pachinko_impact",
                                 "--watchdog-timeout", "0"], cwd=run,
                                env=dict(env, PPR_PACHINKO_OUTPUT=str(run)),
                                stdout=log, stderr=subprocess.STDOUT)
    print(name, result.returncode, flush=True)
    assert len(list(run.glob("lab_*.pprbasin"))) == 50
