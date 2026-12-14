"""Stage from volume_trial.py binaries. Run from the checkout root."""
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
root, capture, profile = (Path(p).resolve() for p in sys.argv[1:4])


def stage(base, out, scale):
    subprocess.run([sys.executable, here.parent / 'core_trial.py', base, out, '--baseline'], check=True)
    if scale == 1:
        return
    shader = out / 'shaders/grid_tiles.slang'
    s = shader.read_text()
    original = (here.parent / 'volume.slang').read_text()
    assert s.count(original) == 1
    start = original.index('    float2 v0 =')
    end = original.index('    // Same contour', start)
    refined = original[:start] + '''    float confidence = smoothstep(0.125, 0.5, refinedVolume(base, f, grid, pages));

''' + original[end:]
    helpers = f'static const float kVolumeScale = {scale}.0;\n' + (here / 'refine.slang').read_text()
    shader.write_text(s.replace(original, refined.replace('float4 volumeContour', helpers + '\nfloat4 volumeContour')))


if sys.argv[4] == 'stage':
    root.mkdir(exist_ok=False)
    for scale in (1, 2, 4):
        stage(profile, root / f'p{scale}', scale)
        if scale != 1:
            stage(capture, root / f'c{scale}', scale)
elif sys.argv[4] == 'capture':
    for tick in (180, 660, 3480):
        for scale in (2, 4):
            d = root / f'{scale}-{tick}'
            d.mkdir()
            with (d / 'run.log').open('w') as log:
                subprocess.run([root / f'c{scale}/app.game', '--display.width', '1920', '--display.height', '720',
                                '--worldgen-profile', 'lighting_lab_repro', '--pixel-scale', '1',
                                '--repro-ticks', str(tick), '--no-focus-throttle', '--auto-exit', '500'],
                               cwd=d, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=540)
            for mode in range(6):
                assert (d / f'done{mode}').read_text().split() == [str(tick), str(mode)]
            print(scale, tick, flush=True)
else:
    raise ValueError('expected stage or capture')
