"""Inject one envelope into fresh copies of the game or gate shaders."""
from pathlib import Path
import shutil
import sys


def inject(shader):
    source = shader.read_text()
    start = 'float2 particleSurfaceFootprint('
    end = 'return particleContourFootprint(density, lower, upper, centre, energy);'
    assert source.count(start) == source.count(end) == 1
    signature = 'ParticleSurfaceMarker marker, out int2 cell)'
    call = 'particleSurfaceFootprint(field_pixel, extent, field_index, marker, cell)'
    assert source.count(signature) == source.count(call) == 1
    source = source.replace(signature, signature[:-1] + ', float2 shift = float2(0))')
    source = source.replace(call, call[:-1] + ', raster_shift)')
    source = source.replace(start, Path(__file__).with_name('core.slang').read_text() + '\n' + start)
    shader.write_text(source.replace(end, '''float4 core = 0.0;
    if (any(density > 0.0) && any(density <= kParticleDensityThreshold) && all(cell >= 0) && all(cell + 1 < extent))
        core = particleCoreEnvelope(cell, lower, shift);
    return particleContourFootprint(density, lower, upper, centre, energy, core);'''))
    density = shader.with_name('grid_particle_density.slang')
    s = density.read_text()
    signature = 'float4 density, float2 lower, float2 upper, float2 marker, float marker_energy) {'
    empty = 'if (all(corners <= kParticleDensityThreshold))'
    add = 'integral += particleContourBody(particleContourCorners(density, lo, hi), lo, hi, marker, marker_mean > 0.0);'
    assert s.count(signature) == s.count(empty) == s.count(add) == 1
    s = s.replace(signature, signature[:-3] + ', float4 core = float4(0)) {')
    s = s.replace(empty, 'if (!any(core > 0.0) && all(corners <= kParticleDensityThreshold))')
    density.write_text(s.replace(add, '''float2 piece = particleContourBody(particleContourCorners(density, lo, hi), lo, hi, marker, marker_mean > 0.0);
            float confidence = core[(x >> 1u) + 2u * (y >> 1u)];
            if (confidence > 0.0) {
                float2 full = particleContourBody(float4(1), lo, hi, marker, marker_mean > 0.0);
                piece = lerp(piece, full, confidence);
            }
            integral += piece;'''))


if __name__ == '__main__':
    base, out = map(Path, sys.argv[1:3])
    out.mkdir(exist_ok=False)
    for folder in ('fonts', 'textures', 'lighting', 'meshes', 'worldgen'):
        (out / folder).symlink_to((base / folder).resolve(), target_is_directory=True)
    shutil.copy2(base / 'app.game', out)
    shutil.copytree(base / 'shaders', out / 'shaders')
    if '--baseline' not in sys.argv:
        inject(out / 'shaders/grid_tiles.slang')
