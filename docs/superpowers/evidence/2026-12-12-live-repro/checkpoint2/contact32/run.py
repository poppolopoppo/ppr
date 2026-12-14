"""Serialized GPU work. Use fresh output directories for each build."""
from pathlib import Path
import os
import json
import subprocess
import sys
import time

root=Path(sys.argv[1]).resolve()
nsys=Path.home()/'.local/nvidia/nsights-system/target-linux-x64/nsys'
here=Path(__file__).resolve().parent
reference=Path.home()/'.cache/ppr-contact32'


def run(folder, command, mode, limit=540, pressure=False):
    env=dict(os.environ,PPR_TRIAL=mode)
    if pressure:
        env.pop('PPR_TEST_GPU_VALIDATION',None)
        env.update(VK_LOADER_LAYERS_DISABLE='VK_LAYER_KHRONOS_validation',VK_LOADER_DEBUG='layer')
    start=time.monotonic()
    with (folder/'run.log').open('w') as stream:
        try:
            code=subprocess.run(command,cwd=folder,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=limit).returncode
        except subprocess.TimeoutExpired:
            code=124
    print(folder.name,code,round(time.monotonic()-start,2),flush=True)
    (folder/'exit').write_text(str(code))
    return code


def game(mode, tick, name, flat=False, profile=False):
    work=root/name
    work.mkdir()
    suffix='-flat' if flat else ''
    runtime=Path(str(reference)+suffix)/'O' if mode=='O' else root/f'app.game{suffix}-run'
    cmd=[runtime/'app.game','--display.width','1920','--display.height','720',
         '--worldgen-profile','lighting_lab_repro','--pixel-scale','1','--repro-ticks',str(tick or 999999),
         '--no-focus-throttle','--auto-exit','500']
    if profile:
        cmd=[nsys,'profile','--sample=none','--cpuctxsw=none','--trace=vulkan,vulkan-annotations',
             '--vulkan-gpu-workload=individual','--output='+str(work/'timing'),*cmd]
    status=run(work,cmd,mode,1800)
    if not status:
        assert all((work/f'done{i}').read_text().split()==[str(tick),str(i)] for i in range(6))
        if mode=='S' and profile:
            assert (work/'frozen.pprbasin').read_bytes()==(root/'traceO/frozen.pprbasin').read_bytes()
        elif mode in ('O','S') and not profile:
            assert (work/'frozen.pprbasin').read_bytes()==(Path(str(reference)+suffix)/f'O{tick}/frozen.pprbasin').read_bytes()
    return status


def gates():
    pattern=r'^(game.tests.(element_calibration_gpu|matter_pressure_gpu)|engine.tests.app.(particle_pachinko_gpu|matter_(fork_gpu|material_gpu|adapter|contact_gpu|schedule_gpu|constitutive_gpu)))$'
    tests=json.loads(subprocess.check_output(['ctest','--test-dir','out/build/clang-rel','--show-only=json-v1','-R',pattern]))['tests']
    assert len(tests)==9
    for test in tests:
        folder=root/test['name']
        folder.mkdir()
        binary,*args=test['command']
        name=Path(binary).name
        runtime=root/(name+'-run')
        for asset in runtime.iterdir():
            (folder/asset.name).symlink_to(asset)
        timeout=next(prop['value'] for prop in test['properties'] if prop['name']=='TIMEOUT')
        run(folder,[runtime/name,*args],'B',timeout,'pressure' in test['name'])


for part in sys.argv[2:]:
    if part in ('profile','remaining'):
        for mode in ('OSB' if part=='profile' else 'SB'):
            game(mode,80,'trace'+mode,profile=True)
    elif part=='gates':
        gates()
    elif part=='flat':
        game('B',3480,'flatB',flat=True)
    elif part=='early':
        for t in [0,30,45,60,84,85]:
            if game('B',t,'B'+str(t)):
                break
    elif part=='repeat':
        game('B',84,'repeat84')
        game('B',85,'repeat85')
    else:
        raise ValueError(part)
