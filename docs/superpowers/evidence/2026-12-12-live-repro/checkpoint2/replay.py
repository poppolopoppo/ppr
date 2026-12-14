"""Run from the checkout root after building engine.tests.app (Linux)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
from reference import stage_reference

root = Path.cwd()
exe = root / "out/build/clang-dev/lib/engine/tests/app/engine.tests.app"
variant = sys.argv[1]
assert variant in ("before", "after", "distribution")
out = Path(sys.argv[2]).resolve()
out.mkdir(parents=True, exist_ok=True)
shutil.copytree(root / "assets/shaders", out / "shaders", dirs_exist_ok=True)
if variant != "distribution":
    stage_reference(out, variant == "after")

env = dict(os.environ, VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING="1",
           LD_PRELOAD="libX11.so.6", UBSAN_OPTIONS="halt_on_error=1",
           LSAN_OPTIONS=f"suppressions={root}/cmake/sanitizers/nvidia.lsan.supp",
           PPR_PACHINKO_OUTPUT=str(out))
start = time.monotonic()
with (out / "run.log").open("w") as log:
    run = subprocess.run(
        [exe, "--run-test", "app/matter_gpu/liquid_pachinko_impact"],
        cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT)
print(variant, run.returncode, time.monotonic() - start)
sys.exit(run.returncode)
