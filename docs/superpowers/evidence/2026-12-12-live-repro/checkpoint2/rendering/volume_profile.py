"""Profile matched release binaries sequentially. Run before starting other GPU work."""
from pathlib import Path
import subprocess
import sys

nsys, a, b, *others = sys.argv[1:]
for folder in (a, b, *others):
    d = Path(folder).resolve()
    with (d / 'volume-profile.log').open('w') as log:
        subprocess.run([nsys, 'profile', '--sample=none', '--cpuctxsw=none',
                        '--trace=vulkan,vulkan-annotations', '--vulkan-gpu-workload=individual',
                        '--output=' + str(d / 'volume'), d / 'app.game', '--display.width', '1920',
                        '--display.height', '720', '--worldgen-profile', 'lighting_lab_repro',
                        '--pixel-scale', '1', '--repro-ticks', '180', '--capture-frame',
                        d / 'volume.png', '--no-focus-throttle', '--auto-exit', '90'],
                       cwd=d, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=150)
    assert (d / 'volume.nsys-rep').stat().st_size > 0

def rows(folder):
    return (Path(folder) / 'volume.pprbasin').read_bytes()[40:40 + 12288*96]

assert len(rows(a)) == 12288*96 and all(rows(a) == rows(d) for d in (b, *others))
