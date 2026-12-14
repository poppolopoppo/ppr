"""Disposable draw-only support scale, unchanged physical rows and filter."""
from pathlib import Path
import sys

thresholds = {'R0':5/28, 'R35':.35, 'R50':.5, 'R65':.65}


def inject(folder, tag):
    def change(file, pairs):
        path = folder/file
        s = path.read_text()
        for old,new in pairs:
            assert s.count(old)==1,old
            s = s.replace(old,new)
        path.write_text(s)

    change('grid_particle_native.slang',[('kParticleCullRadiusScale = 3.0625','kParticleCullRadiusScale = 6.125')])
    change('grid_particle_density.slang',[
        ('kParticleDensityThreshold = 5.0 / 28.0',f'kParticleDensityThreshold = {thresholds[tag]}')])
    change('grid_tiles.slang',[
        ('float support_radius = particle.m_radius_m','float support_radius = 2.0 * particle.m_radius_m'),
        ('float support_extent = particle.m_radius_m','float support_extent = 2.0 * particle.m_radius_m'),
        ('min(particle.m_radius_m, layer)','min(2.0 * particle.m_radius_m, layer)'),
        ('min(row.m_radius_m, layer)','min(2.0 * row.m_radius_m, layer)'),
        ('float support = row.m_radius_m','float support = 2.0 * row.m_radius_m'),
        ('particleMarkerReferenceAreaContentPx2(row.m_radius_m','particleMarkerReferenceAreaContentPx2(2.0 * row.m_radius_m'),
        ('weight *= 0.25;\n    if (!(weight > 0.0))','weight *= 0.0625;\n    if (!(weight > 0.0))')])


if __name__ == '__main__':
    inject(Path(sys.argv[1])/'shaders',sys.argv[2])
