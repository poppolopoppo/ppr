"""Capture unmodified O/L/C shaders on an independent flat-floor lab bed."""
import os
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
study, root = map(lambda arg: Path(arg).resolve(),sys.argv[1:])
root.mkdir(exist_ok=False)
expected = {
    'O': ('cdfbd01413f74625988a75b173d44b78470a8a06769ab19813b43447ae1280b0',
          '381abcbbbb8069403d8ca964fe115572b2946ad85f98f0bbcc52ec01f293df20'),
    'L': ('38981abb19c71d54cf2f4e1878bfb9ebd07aec4677ee45dbd18df5dbd2d4f1e4',
          '55baa8b0a4fce94e63cfc5bfc2f3fcc3dc8c760ea0de2227a7fa35e29aa4c9fd'),
    'C': ('4c33432839c1a627e0e76eee3d9750c1adc535a33d1745aa4579480fc73214ed',
          '55baa8b0a4fce94e63cfc5bfc2f3fcc3dc8c760ea0de2227a7fa35e29aa4c9fd'),
}
build = root/'build'
subprocess.run([sys.executable,here.parent/'energy/stage.py',build,'engine.tests.app','--baseline','--pool'],check=True)
for tag in 'OLC':
    d = root/tag
    d.mkdir()
    shutil.copy2(build/'capture',d/'capture')
    shutil.copytree(build/'shaders',d/'shaders')
    for f,digest in zip(['solver.slang','fork_core.slang'],expected[tag]):
        rel = Path('shaders/pbmpm')/f
        shutil.copy2(study/tag/rel,d/rel)
        assert sha256((d/rel).read_bytes()).hexdigest()==digest
    env = dict(os.environ, LD_PRELOAD='libX11.so.6', VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING='1',
               UBSAN_OPTIONS='halt_on_error=1', PPR_PACHINKO_OUTPUT=str(d),
               LSAN_OPTIONS='suppressions='+str(Path('cmake/sanitizers/nvidia.lsan.supp').resolve()))
    with (d/'run.log').open('w') as log:
        subprocess.run([d/'capture','--run-test','app/matter_gpu/liquid_pachinko_impact','--watchdog-timeout','0'],
                       env=env,cwd=d,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=600)
    print(tag,(d/'lab_water_tick_3480.pprbasin').stat().st_size)
