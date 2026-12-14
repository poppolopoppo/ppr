"""Use a fresh directory per paused process; never reuse an old arm/done file."""
import argparse
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("out", type=Path)
parser.add_argument("baseline", type=Path)
parser.add_argument("candidate", type=Path)
options = parser.parse_args()
root = options.out.resolve()
root.mkdir(exist_ok=False)
pairs = []
for tick in (180, 660, 3480):
    folders = []
    for label, game in zip("AB", (options.baseline, options.candidate)):
        directory = root / f"{label}{tick}"
        directory.mkdir()
        folders.append(directory.name)
        with (directory / "run.log").open("w") as log:
            subprocess.run([game.resolve() / "app.game", "--display.width", "1920", "--display.height", "720",
                            "--worldgen-profile", "lighting_lab_repro", "--pixel-scale", "1",
                            "--repro-ticks", str(tick), "--no-focus-throttle", "--auto-exit", "360"],
                           cwd=directory, stdout=log, stderr=subprocess.STDOUT, timeout=390, check=True)
        for mode in range(6):
            if (directory / f"done{mode}").read_text().split() != [str(tick), str(mode)]:
                raise ValueError(f"{directory} mode {mode}: tick mismatch")
    pairs.append(f"{tick}:{folders[0]}:{folders[1]}")
subprocess.run(["python3", Path(__file__).resolve().with_name("contributions.py"), *pairs], cwd=root, check=True)
