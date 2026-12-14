"""Recompile only the experimental host object and relink a disposable Linux runtime."""
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
out = Path(sys.argv[1]).resolve()
exe = sys.argv[2]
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


def replace(s, a, b):
    assert s.count(a) == 1, a
    return s.replace(a, b)


for name in ('solver.slang', 'fork_core.slang'):
    assert (out / 'shaders/pbmpm' / name).read_bytes() == (Path('assets/shaders/pbmpm') / name).read_bytes()
shader = out / 'shaders/pbmpm/solver.slang'
s = shader.read_text()
anchor = '// Shared absolute totals bound every signed prefix before the global merge.'
s = replace(s, anchor, (here / 'pair.slang').read_text() + '\n' + anchor)
s = replace(s, 'Particle p=loadParticle(row);', '''Particle p=loadParticle(row);
        if (FirstStage) bondShift<true>(row, p);''')
s = replace(s, 'p=integration(p,row,shift);', '''shift += bondShift<false>(row, p);
                    p=integration(p,row,shift);''')
shader.write_text(s)

lines = subprocess.check_output(['ninja', '-t', 'commands', exe], cwd=build, text=True).splitlines()
link, = [shlex.split(line.split(' && ')[1]) for line in lines if f' -o {src.relative_to(build)}/{exe} ' in line]
cmd, = [shlex.split(line) for line in lines if line.startswith('/usr/bin/clang++ ') and line.endswith('/Matter.Gpu.cpp')]
original = Path(cmd[-1])
source = original.read_text()
member = 'rhi::ComPtr<rhi::IBuffer> m_contour_words;'
source = replace(source, member, member + '\n        rhi::ComPtr<rhi::IBuffer> m_sites;')
anchor = 'PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_rows", buffers.m_rows));'
source = replace(source, anchor, anchor + '''
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_sites", m_sites));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_bucketIndex", buffers.m_bucket_index));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_activeBuckets", buffers.m_active_buckets));''')
anchor = 'Array<rhi::ComPtr<rhi::IShaderObject>> dispatch_roots;'
source = replace(source, anchor, '''const u64 site_bytes = 16ull * std::max(1u, state.m_profile.m_particle_count);
        if (not state.m_sites or state.m_sites->getDesc().size < site_bytes) {
            rhi::ComPtr<rhi::IBuffer> sites;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(*state.m_device, site_bytes, 16u, nullptr, "Frozen liquid sites", sites));

            state.m_sites = std::move(sites);
        }

        ''' + anchor)
anchor = 'encoder->setBufferState(state.m_particles.m_working_hot, rhi::ResourceState::UnorderedAccess);'
source = replace(source, anchor, anchor + '''
                encoder->setBufferState(state.m_sites, rhi::ResourceState::UnorderedAccess);''')
path = out / original.name
path.write_text(source)
with (out / 'style.log').open('w') as log:
    for args in [['format_cpp.py', '--mode', 'fix', '--paths'], ['format_cpp.py', '--paths'],
                 ['check_semantic_style.py', '--files']]:
        subprocess.run([sys.executable, 'scripts/' + args[0], *args[1:], path], stdout=log, stderr=subprocess.STDOUT,
                       check=True)
obj = str(path)+'.o'
cmd.insert(1, '-I'+str(original.parent))
cmd[-1] = str(path)
cmd[cmd.index('-o')+1] = obj
cmd[cmd.index('-MF')+1] = obj+'.d'
subprocess.run(cmd, cwd=build, check=True)
link[link.index('-o')+1] = str(out / exe)
if '-Xlinker' in link:
    del link[link.index('-Xlinker'):link.index('-Xlinker')+2]
link.insert(link.index('-o'), obj)
subprocess.run(link, cwd=build, check=True)
