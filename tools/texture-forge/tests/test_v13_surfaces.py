"""Standalone regressions for matte terrain, ore regions and authored surfaces."""
import sys
from pathlib import Path
import numpy as np
import tempfile
from PIL import Image
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ppr_export_stylized as E
from forge.diffusion.channels import roughness_from_albedo


def test_matte_terrain():
    rng = np.random.default_rng(9)
    a = rng.random((64, 64, 3)).astype(np.float32)
    for name in ['basalt', 'granite', 'sandstone', 'masonry', 'dirt', 'sand']:
        rough = roughness_from_albedo(a, 0.7, name=name)
        assert rough.min() >= 0.84, (name, rough.min())
        assert rough.mean() > 0.89, (name, rough.mean())
    gem = roughness_from_albedo(a, 0.08, name='ruby')
    metal = roughness_from_albedo(a, 0.3, name='copper')
    assert gem.mean() < 0.15 and metal.mean() < 0.4


def test_ore_regions():
    a = np.full((64, 64, 3), 0.35, np.float32)
    a[16:48, 20:44] = [0.1, 0.5, 0.12]
    mask = np.zeros((64, 64), np.float32)
    mask[16:48, 20:44] = 1
    rough = E.roughness_data(a, 0.5, name='copper_ore', mineral_mask=mask)
    glow = E.emissive_data(a, 'copper_ore', '#C07F47', mineral_mask=mask)
    assert rough[mask == 0].min() > 0.85
    assert rough[mask == 1].max() < 0.35
    assert glow[mask == 0].max() == 0
    assert glow[mask == 1].mean() > 0.08


def test_authored_sources():
    for n in ['masonry', 'copper', 'iron', 'aluminum', 'glass']:
        src, mode = E.family_albedo(E.FAMILY_OF[n], n)
        assert mode == 'authored-default', (n, mode)
        assert E.technique_of(n) == 'authored'
    assert E.FAMILY_OF['masonry'] == 'manufactured'



def test_authored_exports():
    original = E.PACK
    with tempfile.TemporaryDirectory() as directory:
        E.PACK = directory
        Path(directory, 'textures').mkdir()
        try:
            for name in ['masonry', 'copper']:
                E.export_material(name, str(Path(E.DEFAULT, 'materials',
                                                 f'asset-material_{name}.toml')))
            root = Path(directory, 'textures')
            a = np.asarray(Image.open(root / 'masonry.png').convert('RGB'), float).mean(-1)
            h = np.asarray(Image.open(root / 'masonry_height.png').convert('L'), float)
            # Four authored blocks across the tile, mortar at each 64px boundary.
            mortar = np.s_[16:48, 62:66]
            face = np.s_[16:48, 24:40]
            assert a[face].mean() > a[mortar].mean() + 5
            assert h[face].mean() > h[mortar].mean() + 10
            metal = np.asarray(Image.open(root / 'copper.png').convert('RGB'), float)
            assert metal[..., 0].mean() > 1.6 * metal[..., 2].mean()
        finally:
            E.PACK = original

def main():
    test_matte_terrain()
    test_ore_regions()
    test_authored_sources()
    test_authored_exports()
    print('PASS test_v13_surfaces')


if __name__ == '__main__':
    main()
