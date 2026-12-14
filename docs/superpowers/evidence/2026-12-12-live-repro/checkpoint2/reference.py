"""Reconstruct the archived shader pair independently of the distribution trial."""
from pathlib import Path
import subprocess


def stage_reference(directory, limiter):
    for name in ("solver.slang", "fork_core.slang"):
        source = subprocess.check_output(["git", "show", f"fb816633:assets/shaders/pbmpm/{name}"])
        (directory / "shaders/pbmpm" / name).write_bytes(source)
    if limiter:
        patch = Path(__file__).with_name("limiter.patch").resolve()
        subprocess.run(["git", "apply", "-p2", patch], cwd=directory, check=True)
