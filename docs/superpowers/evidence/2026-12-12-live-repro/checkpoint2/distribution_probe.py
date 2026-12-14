"""Out-of-tree instrumented replay: capture fork bytes and a late impact window."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

root = Path.cwd()
build = root / "out/build/clang-dev"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
commands = subprocess.check_output(["ninja", "-t", "commands", "engine.tests.app"], cwd=build, text=True).splitlines()
link = shlex.split(next(c for c in commands if " -o lib/engine/tests/app/engine.tests.app " in c).split(" && ")[1])
for part in ("MatterFork", "MatterGpu"):
    path = root / f"lib/engine/tests/app/App.{part}.Tests.cpp"
    text = path.read_text()
    if part == "MatterFork":
        anchor = "PPR_TEST_ASSERT(snapshot.m_particles.size() == original_rows.size());"
        assert text.count(anchor) == 1
        text = text.replace(anchor, anchor + '''
        std::ofstream record("fork.bin", std::ios::binary | std::ios::app);
        record.write(reinterpret_cast<const char*>(snapshot.m_particles.data()),
                     static_cast<std::streamsize>(snapshot.m_particles.size() * sizeof(matter::GpuParticle)));
        record.flush();
        PPR_TEST_ASSERT(record.good());
''')
    else:
        text = text.replace("evidence ? 3480u : 182u", "evidence ? 3540u : 182u")
        text = text.replace("tick != 3480u and", "not (tick >= 3420u and tick % 30u == 0u) and")
    (out / path.name).write_text(text)
    cc = shlex.split(next(c for c in commands if c.startswith("/usr/bin/clang++") and str(path) in c))
    obj = cc[cc.index("-o") + 1]
    target = str(out / (part + ".o"))
    cc[cc.index("-o") + 1] = target
    cc[cc.index("-MF") + 1] = str(out / (part + ".d"))
    cc[-1] = str(out / path.name)
    cc.insert(1, "-I" + str(path.parent))
    subprocess.run(cc, cwd=build, check=True)
    link[link.index(obj)] = target
link[link.index("-o") + 1] = str(out / "probe")
link = ["--dependency-file=" + str(out / "probe.dep") if t.startswith("--dependency-file=") else t for t in link]
subprocess.run(link, cwd=build, check=True)

for source in map(Path, sys.argv[2:]):
    run = out / source.name
    run.mkdir(exist_ok=True)
    shutil.copytree(source / "shaders", run / "shaders", dirs_exist_ok=True)
    env = dict(os.environ, VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING="1",
               LD_PRELOAD="libX11.so.6", UBSAN_OPTIONS="halt_on_error=1",
               LSAN_OPTIONS=f"suppressions={root}/cmake/sanitizers/nvidia.lsan.supp",
               PPR_PACHINKO_OUTPUT=str(run))
    (run / "fork.bin").unlink(missing_ok=True)
    for leaf, log in [("matter_fork/production_k2_stages_tick2_and_restored22_match_actual_wgsl", "fork.log"),
                      ("matter_gpu/liquid_pachinko_impact", "run.log")]:
        with (run / log).open("w") as stream:
            result = subprocess.run([out / "probe", "--run-test", "app/" + leaf, "--watchdog-timeout", "0"],
                                    cwd=run, env=env, stdout=stream, stderr=subprocess.STDOUT)
        print(run, log, result.returncode, flush=True)
        if log == "fork.log":
            result.check_returncode()
    assert len(list(run.glob("lab_*.pprbasin"))) == 70
