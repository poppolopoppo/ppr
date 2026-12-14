"""Use the staged production scene; one paused process per state, six modes."""
from pathlib import Path
import shutil
import subprocess
import sys
import os

here = Path(__file__).resolve().parent
ticks = (0, 30, 45, 60, 89, 90, 91, 120, 178, 179, 180, 181, 182, 240, 300, 359, 360, 361, 480, 660, 3480)


def stage(base, out, tag):
    subprocess.run([sys.executable, here.parent/'rendering/core_trial.py', base, out, '--baseline'], check=True)
    if tag == 'O':
        for name in ('solver.slang', 'fork_core.slang'):
            path = f'assets/shaders/pbmpm/{name}'
            (out/'shaders/pbmpm'/name).write_bytes(subprocess.check_output(['git', 'show', 'fb816633:'+path]))
    elif tag == 'L':
        p = out/'shaders/pbmpm/solver.slang'
        s = p.read_text()
        assert s.count('bool redistribute = ') == 1
        p.write_text(s.replace('bool redistribute = ', 'bool redistribute = false && '))
    elif tag != 'C':
        from radius import inject
        inject(out/'shaders', tag)


if __name__ == '__main__':
    base, root = (Path(s).resolve() for s in sys.argv[1:3])
    root.mkdir(exist_ok=True)
    for tag in sys.argv[3:]:
        runtime = root/tag
        if not runtime.exists():
            stage(base, runtime, tag)
        for tick in (tuple(map(int,os.environ['TICKS'].split(','))) if 'TICKS' in os.environ else ticks):
            d = root/f'{tag}{tick}'
            if not d.exists():
                assert shutil.disk_usage(root).free > 3*2**30
                d.mkdir()
                with (d/'run.log').open('w') as stream:
                    subprocess.run([runtime/'app.game', '--display.width', '1920', '--display.height', '720',
                                    '--worldgen-profile', 'lighting_lab_repro', '--pixel-scale', '1',
                                    '--repro-ticks', str(tick or 999999), '--no-focus-throttle', '--auto-exit', '500'],
                                   cwd=d, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=540)
            for mode in range(6):
                assert (d/f'done{mode}').read_text().split() == [str(tick), str(mode)], d
                assert (d/f'stage{mode}.camera').stat().st_size == 72
            assert (d/'frozen.pprbasin').stat().st_size > 12288*96
            print(tag, tick, flush=True)
