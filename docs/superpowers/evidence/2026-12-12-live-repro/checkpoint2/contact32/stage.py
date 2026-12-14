"""Build isolated clang-rel trial overlays. No writes into the build or source tree."""
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
build = Path('out/build/clang-rel').resolve()
out = Path(sys.argv[1]).resolve()
out.mkdir()


def edit(s, a, b):
    assert s.count(a)==1, a
    return s.replace(a,b)


def shader(s):
    pos = s.index('void fusedIteration<')
    s = s[:pos]+(here/'contact.slang').read_text()+'\n'+s[pos:]
    s = edit(s, 'let Cooperative : bool>(uint lane,uint3 group)', 'let Cooperative : bool, let Trial : bool>(uint lane,uint3 group)')
    s = s.replace('fusedIteration<true, false>', 'fusedIteration<true, false, false>').replace(
        'fusedIteration<true, true>', 'fusedIteration<true, true, false>').replace(
        'fusedIteration<false, false>', 'fusedIteration<false, false, false>').replace(
        'fusedIteration<false, true>', 'fusedIteration<false, true, false>')
    s = edit(s,'if (groupIndex>=g_sparseCounters[2]) return;', '''if (groupIndex>=g_sparseCounters[2]) return;
    uint part=g_sparse.reserved0;
    if (Trial && (part==1 || part==3)) {
        if (g_sparse.reserved1!=0) trialPairs(lane,groupIndex,part==3);
        return;
    }''')
    s = edit(s,'if (valid && (!bootstrap', 'if ((!Trial || part==0) && valid && (!bootstrap')
    s = edit(s,'if (bootstrap) {\n        checkBootstrapGridCoverage', '''if (Trial && part==2) {
        // Consume the published gather, not a repeated grid projection.
    } else if (bootstrap) {
        checkBootstrapGridCoverage''')
    s = edit(s,'if (!FirstStage && propertiesUsable) {','''if (Trial && part==2 && propertiesUsable) {
            uint addr=trialBase(row);
            if (g_sparse.reserved1!=0 && p.material==MaterialLiquid && p.volume==0.25) {
                float2 delta=trialKick(addr);
                p.displacementX+=delta.x;
                p.displacementY+=delta.y;
            }
            if (deformationOperandsUsable(p,row)) {
                p=integration(p,row);
                applySandVolumeImpulse(p,asfloat(g_trial[addr+6]));
            }
            if (validParticle(p,row)) saveParticle(row,p);
        } else if (!FirstStage && propertiesUsable) {''')
    a='p.deformationDisplacement=scale(B,4.0); p.displacementX=d.x; p.displacementY=d.y;'
    s = edit(s,a,'''if (Trial) {
                uint addr=trialBase(row);
                trialStore(addr,oldPosition);
                trialStore(addr+2,float2(p.displacementX,p.displacementY));
                trialStore(addr+4,d);
                g_trial[addr+6]=asint(referenceVolume);
                g_trial[addr+7]=0;
                g_trial[addr+8]=0;
                g_trial[addr+9]=0;
            }
            '''+a)
    s = edit(s,'if (g_parameters.reserved0 + 1u >= g_parameters.reserved1) {',
             'if (!Trial && g_parameters.reserved0 + 1u >= g_parameters.reserved1) {')
    s = edit(s,'        Particle updated=p;', '''        if (Trial && part==0) return;
        Particle updated=p;''')
    s = edit(s,'    if (lane<bucket.count) {\n        uint row=g_rows', '''    if (Trial && part==0 && lane>=bucket.count) return;
    if (lane<bucket.count) {
        uint row=g_rows''')
    return s+'''
[shader("compute")][numthreads(64,1,1)]
void trialStage(uint lane:SV_GroupIndex,uint3 group:SV_GroupID) {
    fusedIteration<false,false,true>(lane,group);
}
[shader("compute")][numthreads(64,1,1)]
void trialStageWave(uint lane:SV_GroupIndex,uint3 group:SV_GroupID) {
    fusedIteration<false,true,true>(lane,group);
}
'''


def host(s):
    s=edit(s,'#include <slang.h>', '#include <slang.h>\n#include <cstdio>')
    for suffix in ('','Wave'):
        a=f'2u> k{suffix}Entries{{"fused0{suffix}", "fused1{suffix}"}}'
        s=edit(s,a,f'3u> k{suffix}Entries{{"fused0{suffix}", "fused1{suffix}", "trialStage{suffix}"}}')
    s=edit(s,'std::array<Kernel, 2u> m_kernels;', '''std::array<Kernel, 3u> m_kernels;
        rhi::ComPtr<rhi::IBuffer> m_trial;
        u32 m_trial_mode{};''')
    s=edit(s,'state->m_content_root = content_root;', '''state->m_content_root = content_root;
        if (const char *const mode = std::getenv("PPR_TRIAL")) {
            state->m_trial_mode = *mode == 'B' ? 2u : (*mode == 'S' ? 1u : 0u);
        }''')
    s=edit(s,'Kernel &kernel = m_kernels[stage == 0u ? 0u : 1u];','''const bool split = m_trial_mode != 0u and m_iterations == 5u and stage >= 4u;
            Kernel &kernel = m_kernels[split ? 2u : (stage == 0u ? 0u : 1u)];''')
    s=edit(s,'m_substep * m_iterations + stage;', 'm_substep * (m_iterations + (m_trial_mode != 0u and m_iterations == 5u ? 3u : 0u)) + stage;')
    s=edit(s,'if (stage + 1u == m_iterations) {','if (stage + 1u >= m_iterations) {')
    s=edit(s,'const auto sparse = m_particles.m_sparse.constants(destination_a, source_generation);','''auto sparse = m_particles.m_sparse.constants(destination_a, source_generation);
            if (split) {
                sparse.m_reserved0 = stage - 4u;
                sparse.m_reserved1 = m_trial_mode - 1u;
            }''')
    a='PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_rows", buffers.m_rows));'
    s=edit(s,a,a+'''
            if (split) {
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_trial", m_trial));
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_bucketIndex", buffers.m_bucket_index));
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_activeBuckets", buffers.m_active_buckets));
            }''')
    s=edit(s,'dispatch_roots.resize(static_cast<std::size_t>(substeps) * iterations);','''const bool split = state.m_trial_mode != 0u and iterations == 5u;
        const u32 stride = iterations + (split ? 3u : 0u);
        dispatch_roots.resize(static_cast<std::size_t>(substeps) * stride);

        const u64 bytes = 128u + 40ull * state.m_profile.m_particle_count;
        if (split and (not state.m_trial or state.m_trial->getDesc().size < bytes)) {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, createBuffer(*state.m_device, bytes, 4u, nullptr, "PBMPM contact trial", state.m_trial));
        }''')
    s=edit(s,'stage = index % iterations;', 'stage = index % stride;')
    s=edit(s,'state.m_kernels[stage == 0u ? 0u : 1u].m_program','state.m_kernels[split and stage >= 4u ? 2u : (stage == 0u ? 0u : 1u)].m_program')
    s=edit(s,'state.m_dispatch_roots.size() == static_cast<std::size_t>(substeps) * iterations','state.m_dispatch_roots.size() == static_cast<std::size_t>(substeps) * stride')
    a='state.m_sparse_encoding_open = true;'
    s=edit(s,a,a+'''
                if (split) {
                    encoder->setBufferState(state.m_trial, rhi::ResourceState::UnorderedAccess);
                    encoder->clearBuffer(state.m_trial, rhi::BufferRange{0u,128u});
                    encoder->globalBarrier();
                }''')
    a='MatterGpu, state.bindAndDispatch(*encoder, stage, destination_a, source_generation, force));'
    s=edit(s,a,a+'''
                        if (split and stage == 4u) {
                            constexpr const char *labels[] = {"Trial.Pairs", "Trial.Consume", "Trial.Sweep"};
                            for (u32 part = 1u; part <= 3u; ++part) {
                                encoder->pushDebugGroup(labels[part-1u], {});
                                PPR_DEFER { encoder->popDebugGroup(); };

                                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.bindAndDispatch(*encoder, stage+part, destination_a, source_generation, force));
                            }
                        }''')
    a='sparse.buffers().m_errors->getDesc().size;'
    s=edit(s,'                                   '+a,'                                   '+a[:-1]+' + (state.m_trial_mode != 0u ? 128u : 0u);')
    a='state.m_particles.m_sparse.buffers().m_errors->getDesc().size);'
    s=edit(s,a,a+'''
                    if (split) {
                        encoder->setBufferState(state.m_trial, rhi::ResourceState::CopySource);
                        encoder->copyBuffer(state.m_particles.m_readback, state.m_particles.m_sparse.buffers().m_errors->getDesc().size, state.m_trial, 0u, 128u);
                    }''')
    a='std::array<u32, 25u> operands;'
    s=edit(s,a,'''if (state.m_trial_mode != 0u and state.m_iterations == 5u) {
            const auto *const stats = reinterpret_cast<const u32 *>(static_cast<const char *>(mapped)+error_bytes);
            std::fprintf(stderr, "TRIAL %llu %u %u %u %u", static_cast<unsigned long long>(state.m_pending_signal), errors[0], errors[2], errors[3], errors[4]);
            for (u32 k = 0u; k < 32u; ++k)
                std::fprintf(stderr, " %u", stats[k]);

            std::fprintf(stderr, "\\n");
        }

        '''+a)
    return s


src=Path('lib/engine/matter/Matter.Gpu.cpp')
cpp=out/src.name
cpp.write_text(host(src.read_text()))
slang=Path('assets/shaders/pbmpm/solver.slang')
shutil.copytree(slang.parent,out/'pbmpm')
shutil.copy2(build/'game/shaders/terrain_numeric.h',out)
trial=out/'pbmpm'/slang.name
trial.write_text(shader(slang.read_text()))
with (out/'style.log').open('w') as log:
    for args in [['format_cpp.py','--mode','fix','--paths'],['format_cpp.py','--paths'],['check_semantic_style.py','--files']]:
        subprocess.run([sys.executable,'scripts/'+args[0],*args[1:],cpp],stdout=log,stderr=subprocess.STDOUT,check=True)
for entry in ['trialStageWave','trialStage','fused0Wave','fused1Wave']:
    subprocess.run([build/'_deps/slang-src/bin/slangc',trial,'-entry',entry,'-target','spirv','-o',out/(entry+'.spv')],check=True)
lines=subprocess.check_output(['ninja','-t','commands','app.game'],cwd=build,text=True).splitlines()
cmd,=[shlex.split(line) for line in lines if line.startswith('/usr/bin/clang++ ') and line.endswith('/Matter.Gpu.cpp')]
obj=str(cpp)+'.o'
cmd.insert(1,'-I'+str(src.resolve().parent))
cmd[-1]=str(cpp)
cmd[cmd.index('-o')+1]=obj
cmd[cmd.index('-MF')+1]=obj+'.d'
subprocess.run(cmd,cwd=build,check=True)

for name, folder in [('app.game','game'),('engine.tests.app','lib/engine/tests/app'),('game.tests','game')]:
    lines=subprocess.check_output(['ninja','-t','commands',name],cwd=build,text=True).splitlines()
    original,=[shlex.split(line.split(' && ')[1]) for line in lines if f' -o {folder}/{name} ' in line]
    if '-Xlinker' in original:
        del original[original.index('-Xlinker'):original.index('-Xlinker')+2]
    for suffix in (['','-flat'] if name=='app.game' else ['']):
        source=Path.home()/'.cache'/('ppr-contact32'+suffix+'-stage') if name=='app.game' else build/folder
        runtime=out/(name+suffix+'-run')
        runtime.mkdir()
        for asset in ('textures','fonts','meshes','worldgen','lighting'):
            if (source/asset).exists():
                (runtime/asset).symlink_to((source/asset).resolve(),target_is_directory=True)
        shutil.copytree(source/'shaders',runtime/'shaders')
        shutil.copy2(trial,runtime/'shaders/pbmpm/solver.slang')
        link=original.copy()
        for path in [Path(obj)]+(list(source.glob('*.cpp.o')) if name=='app.game' else []):
            current=[x for x in link if x.endswith('/'+path.name)]
            if current:
                link[link.index(current[0])]=str(path)
            else:
                link.insert(link.index('-o'),str(path))
        link[link.index('-o')+1]=str(runtime/name)
        subprocess.run(link,cwd=build,check=True)
