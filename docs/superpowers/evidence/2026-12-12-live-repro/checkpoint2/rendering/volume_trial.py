"""Staged Linux A/B only. Snapshot the solver's last scatter with its published row pair."""
from pathlib import Path
import shlex
import subprocess


def replace(s, a, b):
    assert s.count(a) == 1, a
    return s.replace(a, b)


def inject(shader):
    s = shader.read_text()
    start = 'float2 particleSurfaceFootprint('
    s = replace(s, start, Path(__file__).with_name('volume.slang').read_text() + '\n' + start)
    sig = 'ParticleSurfaceMarker marker, out int2 cell)'
    call = 'particleSurfaceFootprint(field_pixel, extent, field_index, marker, cell)'
    s = replace(s, sig, sig[:-1] + ', float2 shift = float2(0))')
    s = replace(s, call, call[:-1] + ', raster_shift)')
    end = 'return particleContourFootprint(density, lower, upper, centre, energy);'
    shader.write_text(replace(s, end, '''if (all(cell >= 0) && all(cell + 1 < extent))
        density = volumeContour(cell, shift, density);
    ''' + end))


def surface(s):
    anchor = 'composite.m_slot_particle_buffers[m_particle_surface_slot] = storage.m_packed;'
    return replace(s, anchor, anchor + '''
        const auto &view = storage.m_view;
        const auto epoch = storage.m_pending_pack ? storage.m_pending_epoch : storage.m_packed_epoch;
        const auto &owner = storage.m_pending_pack ? storage.m_pending_packed_metadata_owner
                                                   : storage.m_packed_metadata_owner;
        const bool current = view.m_numerical and view.current() and view.m_device_epoch == epoch and
                             view.m_metadata == owner and view.m_numerical->getDesc().label and
                             std::string_view(view.m_numerical->getDesc().label) == "Rows with sparse volume";
        auto *const field_buffer = current ? view.m_numerical.get() : storage.m_packed.get();
        const std::array<u32, 4> volume_view{
            current ? static_cast<u32>(field_buffer->getDesc().size - 72u) : 0u,
            static_cast<u32>(epoch), static_cast<u32>(epoch >> 32u),
            std::bit_cast<u32>(static_cast<float>(view.m_origin))};

        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_volume"].setBinding(rhi::Binding(field_buffer)));
        rhi::ShaderCursor volume_cursor{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_volume_view"].getDereferenced(volume_cursor));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, volume_cursor.setData(volume_view.data(), sizeof(volume_view)));''')


def matter(s):
    anchor = 'const ParticleWrite empty_hot{};'
    s = replace(s, anchor, anchor + '''
            const auto &tiles = (reuse_sparse ? current.m_sparse : replacement.m_sparse).buffers();
            const u64 extra = tiles.m_page_index[0]->getDesc().size + tiles.m_payload[0]->getDesc().size;
            const u64 bytes = replacement.m_hot_bytes + ((extra + 71u) / 72u + 1u) * 72u;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                bytes <= 128ull * 1024u * 1024u ? std::error_code{} : std::make_error_code(std::errc::value_too_large));

            if (not append)
                hot_rows.resize(bytes / sizeof(ParticleWrite));''')
    assert s.count('replacement.m_hot_bytes, sizeof(ParticleWrite)') == 2
    s = s.replace('replacement.m_hot_bytes, sizeof(ParticleWrite)', 'bytes, sizeof(ParticleWrite)')
    for side in ('committed', 'working'):
        s = replace(s, f'"PBMPM {side} hot rows"', '"Rows with sparse volume"')
    anchor = 'encoder->setBufferState(cold_destination, rhi::ResourceState::CopyDestination);'
    s = replace(s, anchor, anchor + '''

        // A newly allocated append destination has no scatter until the next tick.
        // Reused rows keep their prior header until commit; the epoch rejects it.
        if (not reuse_rows) {
            const std::array<u32, 10> empty{};
            const u64 header = hot_destination->getDesc().size - sizeof(ParticleWrite);
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, encoder->uploadBufferData(hot_destination, header, sizeof(empty), empty.data()));
        }
''')
    anchor = 'encoder->pushDebugGroup("PBMPM.StatusCopy", {});'
    return replace(s, anchor, '''encoder->pushDebugGroup("Volume.Publish", {});
                    const auto &tiles = state.m_particles.m_sparse.buffers();
                    const auto &index = tiles.m_page_index[source_a ? 0u : 1u];
                    const auto &payload = tiles.m_payload[source_a ? 0u : 1u];
                    const auto &output = state.m_particles.m_working_hot;
                    const u64 base = state.m_particles.m_hot_bytes;
                    const u64 data = base + index->getDesc().size;
                    const u64 header = output->getDesc().size - sizeof(ParticleWrite);
                    PPR_ASSERT(data + payload->getDesc().size <= header);

                    const auto grid = state.m_particles.m_sparse.constants();
                    const u64 epoch = state.m_accounting.m_epoch + 1u;
                    const std::array<u32, 10> fields{grid.m_width, grid.m_height, grid.m_page_columns,
                        source_generation, static_cast<u32>(base), static_cast<u32>(data), grid.m_page_capacity,
                        state.m_profile.m_use_grid_volume_for_liquid ? state.m_profile.m_fixed_point_multiplier : 0u,
                        static_cast<u32>(epoch), static_cast<u32>(epoch >> 32u)};

                    encoder->setBufferState(index, rhi::ResourceState::CopySource);
                    encoder->setBufferState(payload, rhi::ResourceState::CopySource);
                    encoder->setBufferState(output, rhi::ResourceState::CopyDestination);
                    encoder->copyBuffer(output, base, index, 0u, index->getDesc().size);
                    encoder->copyBuffer(output, data, payload, 0u, payload->getDesc().size);
                    const auto published = encoder->uploadBufferData(output, header, sizeof(fields), fields.data());
                    encoder->popDebugGroup();
                    PPR_RETURN_ERROR_ON_FAIL(MatterGpu, published);
                }

                {
                    ''' + anchor)


def link_volume(build, out, exe, instrumented=False):
    lines = subprocess.check_output(['ninja', '-t', 'commands', exe], cwd=build, text=True).splitlines()
    link, = [shlex.split(line.split(' && ')[1]) for line in lines if ' -o ' in line
             and f'/{exe} ' in line.split(' -o ')[-1][:80]]
    link[link.index('-o')+1] = str(out / exe)
    if '-Xlinker' in link:
        del link[link.index('-Xlinker'):link.index('-Xlinker')+2]
    for name, transform in [('Matter.Gpu.cpp', matter), ('App.Renderer.GridPass.ParticleSurface.cpp', surface)]:
        cmds = [shlex.split(line) for line in lines if line.startswith('/usr/bin/clang++ ') and line.endswith('/'+name)]
        if not cmds:
            assert exe == 'engine.tests.asset'
            continue
        cmd, = cmds
        src = Path(cmd[-1])
        path = out / name
        path.write_text(transform(path.read_text() if instrumented and transform == surface else src.read_text()))
        subprocess.run(['python3', 'scripts/format_cpp.py', '--mode', 'fix', '--paths', path], check=True)
        obj = str(path)+'.o'
        cmd.insert(1, '-I'+str(src.parent))
        cmd[-1] = str(path)
        cmd[cmd.index('-o')+1] = obj
        cmd[cmd.index('-MF')+1] = obj+'.d'
        subprocess.run(cmd, cwd=build, check=True)
        link.insert(link.index('-o'), obj)
    if instrumented:
        for name in ('Game.Application.cpp', 'App.Renderer.ReconstructionPass.cpp', 'App.Application.Editor.Resolve.cpp'):
            obj, = [x for x in link if x.endswith('/'+name+'.o')] or [None]
            if obj:
                link.remove(obj)
            link.insert(link.index('-o'), str(out / name)+'.o')
    subprocess.run(link, cwd=build, check=True)


if __name__ == '__main__':
    import sys
    out = Path(sys.argv[1]).resolve()
    inject(out / 'shaders/grid_tiles.slang')
    link_volume(Path('out/build/clang-rel').resolve(), out, 'app.game', '--capture' in sys.argv)
