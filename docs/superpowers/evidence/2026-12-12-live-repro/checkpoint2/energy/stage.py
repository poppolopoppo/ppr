"""Out-of-tree surface-energy runtime, plus separate revised-map capture executable."""
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
out = Path(sys.argv[1]).resolve()
exe = sys.argv[2]
baseline = '--baseline' in sys.argv
build = Path('out/build', 'clang-rel' if exe == 'app.game' else 'clang-dev').resolve()
src = build / ('lib/engine/tests/app' if exe == 'engine.tests.app' else 'game')
out.mkdir(exist_ok=False)
for folder in ('fonts', 'lighting', 'meshes', 'textures', 'worldgen'):
    if (src / folder).exists():
        (out / folder).symlink_to(src / folder, target_is_directory=True)
shutil.copytree(src / 'shaders', out / 'shaders')
if exe != 'app.game':
    tests = (src / 'CTestTestfile.cmake').read_text()
    (out / 'CTestTestfile.cmake').write_text(tests.replace(str(src), str(out)))


def edit(s, old, new):
    assert s.count(old) == 1, old
    return s.replace(old, new)


for name in ('solver.slang', 'fork_core.slang'):
    if '--pool' in sys.argv:
        # pool.py installs each frozen shader pair before running the probe.
        assert baseline and exe == 'engine.tests.app'
        continue
    assert (out / 'shaders/pbmpm' / name).read_bytes() == (Path('assets/shaders/pbmpm') / name).read_bytes()
lines = subprocess.check_output(['ninja', '-t', 'commands', exe], cwd=build, text=True).splitlines()
link, = [shlex.split(line.split(' && ')[1]) for line in lines if f' -o {src.relative_to(build)}/{exe} ' in line]
if '-Xlinker' in link:
    del link[link.index('-Xlinker'):link.index('-Xlinker')+2]


def compile_object(name, transform):
    cmd, = [shlex.split(line) for line in lines if line.startswith('/usr/bin/clang++ ') and line.endswith('/'+name)]
    original = Path(cmd[-1])
    path = out / name
    path.write_text(transform(original.read_text()))
    with (out / 'style.log').open('a') as log:
        for args in [['format_cpp.py', '--mode', 'fix', '--paths'], ['format_cpp.py', '--paths'],
                     ['check_semantic_style.py', '--files']]:
            subprocess.run([sys.executable, 'scripts/' + args[0], *args[1:], path], stdout=log,
                           stderr=subprocess.STDOUT, check=True)
    obj = str(path)+'.o'
    cmd.insert(1, '-I'+str(original.parent))
    cmd[-1] = str(path)
    old = cmd[cmd.index('-o')+1]
    cmd[cmd.index('-o')+1] = obj
    cmd[cmd.index('-MF')+1] = obj+'.d'
    subprocess.run(cmd, cwd=build, check=True)
    if old in link:
        link[link.index(old)] = obj
    else:
        link.insert(link.index('-o'), obj)


def bind(s):
    anchor = 'PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_rows", buffers.m_rows));'
    return edit(s, anchor, anchor + '''
            if (stage == 0u) {
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_bucketIndex", buffers.m_bucket_index));
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_activeBuckets", buffers.m_active_buckets));
            }
''')


def revised_bed(s):
    # Separate evidence-only executable. Leave the established impact gate
    # and its calibrated map and assertions in the original test executable.
    s = edit(s, 'row.m_position_y += 82.0f;', 'row.m_position_y += 94.0f;')
    start = s.index('            return labBasinSolidCell(x, y) or', s.index('PPR_UNIT_TEST (liquid_pachinko_impact)'))
    end = s.index('        };', start)
    s = s[:start] + '''            const bool wall = x < 96u and y < 80u and (x < 2u or x >= 94u or y < 2u);
            const bool centre = (y >= 52u and y < 54u) or (y >= 40u and y < 42u);
            const bool stagger = (y >= 28u and y < 30u) or (y >= 16u and y < 18u);

            return wall or
                   (centre and x >= 4u + 2u * quarter and x < 12u + 2u * quarter) or
                   (stagger and ((x >= 5u + quarter and x < 11u + quarter) or
                                 (x >= 5u + 3u * quarter and x < 11u + 3u * quarter))) or
                   (y >= 84u and y < 86u and x >= 40u and x < 56u);
''' + s[end:]
    start = s.index('        // Baseline at 180: 132/86')
    end = s.index('    };', start)
    return s[:start] + '''        // Probe only: the two-story impact thresholds do not apply to this bed.
        PPR_TEST_ASSERT(evidence.has_value());
''' + s[end:]


def pool(s):
    # Same material and publication path, flat open basins, no splitters.
    s = revised_bed(s)
    s = edit(s, 'row.m_position_y += 94.0f;', 'row.m_position_y += 34.0f;')
    start = s.index('            const u32 quarter = ', s.index('PPR_UNIT_TEST (liquid_pachinko_impact)'))
    end = s.index('        };', start)
    return s[:start] + '''            x = (x - 32u) % 120u;
            y -= 32u;

            return x < 96u and y < 80u and (x < 2u or x >= 94u or y < 2u);
''' + s[end:]


if not baseline:
    shader = out / 'shaders/pbmpm/solver.slang'
    anchor = 'bool reserveWorkgroupMerge('
    s = edit(shader.read_text(), anchor, (here / 'surface.slang').read_text() + '\n' + anchor)
    anchor = '        if (scatterable) {\n            for (int i=0;i<3;++i)'
    shader.write_text(edit(s, anchor, '''        if (scatterable) {
            if (FirstStage) scatterSurfaceEnergy(row, p, weights, origin);
            for (int i=0;i<3;++i)'''))
    compile_object('Matter.Gpu.cpp', bind)
link[link.index('-o')+1] = str(out / exe)
if baseline:
    shutil.copy2(src / exe, out / exe)
else:
    subprocess.run(link, cwd=build, check=True)
if exe == 'engine.tests.app':
    compile_object('App.MatterGpu.Tests.cpp', pool if '--pool' in sys.argv else revised_bed)
    link[link.index('-o')+1] = str(out / 'capture')
    subprocess.run(link, cwd=build, check=True)
