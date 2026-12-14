"""Additional rejection-only witness; separate shader copy and no policy change."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

root=Path(sys.argv[1]).resolve()
vectors='--vectors' in sys.argv
runtime=root/('vector-witness' if vectors else 'witness')
shutil.copytree(root/'app.game-run',runtime,symlinks=True)
path=runtime/'shaders/pbmpm/solver.slang'
s=path.read_text()
anchor='recordError(512u,j,17u,i);'
assert s.count(anchor)==1
path.write_text(s.replace(anchor,'''if (recordError(512u,j,17u,i,0xffffffffu)) {
                        g_trial[8]=asint(distance);
                        g_trial[9]=asint(closest);
                        g_trial[10]=asint(length(after));
                        g_trial[11]=asint(t);
                        g_trial[12]=asint(dot(after,sep));
                        g_trial[13]=asint(length(motion));
                        g_trial[14]=asint(approach);
                        g_trial[15]=asint(rc);
                    }'''))
if vectors:
    path.write_text(path.read_text().replace('g_trial[8]=asint(distance);','''trialStore(8,sep);
                        trialStore(10,after);''').replace('g_trial[9]=asint(closest);','')
                    .replace('g_trial[10]=asint(length(after));','').replace('g_trial[11]=asint(t);',''))
subprocess.run(['out/build/clang-rel/_deps/slang-src/bin/slangc',path,'-entry','trialStageWave',
                '-target','spirv','-o',runtime/'witness.spv'],check=True)
work=root/('vectors' if vectors else 'rejection')
work.mkdir()
with (work/'run.log').open('w') as log:
    status=subprocess.run([runtime/'app.game','--display.width','1920','--display.height','720',
                           '--worldgen-profile','lighting_lab_repro','--pixel-scale','1','--repro-ticks','85',
                           '--no-focus-throttle','--auto-exit','500'],env=dict(os.environ,PPR_TRIAL='B'),
                          cwd=work,stdout=log,stderr=subprocess.STDOUT,timeout=540)
assert status.returncode==34
