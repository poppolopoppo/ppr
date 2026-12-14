"""Check the authored particle optics in the shipped pack, independent of the cook."""
import math
from pathlib import Path
import tomllib
import unittest


PACK = Path(__file__).resolve().parents[2] / "assets/worldgen/default/materials"
COHORTS = {
    "L": """lab_emitter lab_green lab_hot_metal lab_pbr_0 lab_pbr_1 lab_pbr_2 lab_pbr_3
            lab_red lab_wall showcase_amber_lamp showcase_cyan_insert showcase_housing
            showcase_pipe_horizontal showcase_pipe_vertical showcase_tread showcase_violet_sculpture
            salt gypsum anhydrite aluminum sulfur snow lab_clay""".split(),
    "M": """algae basalt breccia calcite chalk clay coal conglomerate copper dirt dolomite gneiss
            granite iron laterite limestone obsidian pumice rust sandstone shale slime tuff wolframite
            ash pebbles regolith sand""".split(),
    "H": "autunite azurite copper_ore emerald fluorite iron_ore phosphorite ruby uranium_ore".split(),
}
SINKS = {"bedrock", "masonry"}


class ParticleOpticsTests(unittest.TestCase):
    def extinction(self, key):
        document = tomllib.loads((PACK / f"asset-material_{key}.toml").read_text(encoding="utf-8"))
        appearance = document["appearance"]
        if key in SINKS or document["representation"] == "particle":
            optics = appearance["transport"]
            self.assertEqual(optics["model"], "absorbing", key)
        else:
            optics = appearance["particle_optics"]
        red = optics["sigma_r_per_m"]
        self.assertEqual((optics["sigma_g_per_m"], optics["sigma_b_per_m"]), (red, red), key)
        self.assertGreater(red, 0.0, key)
        return red

    def test_shipped_retune_matches_the_cohort_bands(self):
        # Pin both ends of each opacity band at the nominal 1/3 m cell.
        bands = {
            "L": ((0.097, 0.099), (0.268, 0.270)),
            "M": ((0.206, 0.208), (0.330, 0.332)),
            "H": ((0.289, 0.291), (0.343, 0.345)),
        }
        population = {}
        for tier, keys in COHORTS.items():
            values = {key: self.extinction(key) for key in keys}
            population.update(values)
            opacities = [-math.expm1(-sigma / 3.0) for sigma in values.values()]
            for actual, (low, high) in zip((min(opacities), max(opacities)), bands[tier], strict=True):
                with self.subTest(tier=tier, low=low, high=high):
                    self.assertLessEqual(low, actual)
                    self.assertLessEqual(actual, high)
        self.assertEqual(len(population), 60)
        self.assertGreaterEqual(max(population.values()) / min(population.values()), 4.0)
        for key in SINKS:
            self.assertEqual(self.extinction(key), 64.0, key)
