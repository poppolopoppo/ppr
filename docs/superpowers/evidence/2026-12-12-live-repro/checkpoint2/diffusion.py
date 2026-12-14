"""Screen mass-centroid redistribution without replacing staged test shaders."""
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys

root = Path.cwd()
exe = root / "out/build/clang-dev/lib/engine/tests/app/engine.tests.app"
out = Path(sys.argv[1]).resolve()
env = dict(os.environ, VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING="1",
           LD_PRELOAD="libX11.so.6", UBSAN_OPTIONS="halt_on_error=1",
           LSAN_OPTIONS=f"suppressions={root}/cmake/sanitizers/nvidia.lsan.supp")
for name in sys.argv[2:]:
    gain, low, high = name.split("_")
    run = out / name
    run.mkdir(parents=True, exist_ok=True)
    shutil.copytree(root / "assets/shaders", run / "shaders", dirs_exist_ok=True)
    path = run / "shaders/pbmpm/solver.slang"
    text = path.read_text()
    assert "massMoment" in text
    text = re.sub(r"-[0-9.]+ \* support \* \(massMoment", f"-{gain} * support * (massMoment", text)
    text = re.sub(r"smoothstep\([0-9.]+, [0-9.]+, localMass", f"smoothstep({low}, {high}, localMass", text)
    path.write_text(text)
    with (run / "run.log").open("w") as log:
        result = subprocess.run([exe, "--run-test", "app/matter_gpu/liquid_pachinko_impact",
                                 "--watchdog-timeout", "0"], cwd=run,
                                env=dict(env, PPR_PACHINKO_OUTPUT=str(run)),
                                stdout=log, stderr=subprocess.STDOUT)
    print(name, result.returncode, flush=True)
    assert len(list(run.glob("lab_*.pprbasin"))) == 50
