from __future__ import annotations

import contextlib
import io
import math
from pathlib import Path
import runpy
import tempfile
import tomllib
import unittest


SCRIPTS = Path(__file__).resolve().parents[1]
MIGRATION = runpy.run_path(str(SCRIPTS / "Migrate-ParticleOptics.py"))
PACK = MIGRATION["PACK_ROOT"]
COHORT = MIGRATION["COHORT"]
SINKS = MIGRATION["SINKS"]
RETUNE_COHORT = frozenset(COHORT) | frozenset(SINKS)
NOMINAL_CELL_METRES = 1.0 / 3.0


def material_path(key: str) -> Path:
    return Path("materials") / f"asset-material_{key}.toml"


def extinction(path: Path, key: str) -> tuple[float, float, float]:
    document = tomllib.loads(path.read_text(encoding="utf-8"))
    appearance = document["appearance"]
    if key in SINKS or document["representation"] == "particle":
        optics = appearance["transport"]
        if optics["model"] != "absorbing":
            raise ValueError(f"{key}: expected an authored absorbing transport row")
    else:
        optics = appearance["particle_optics"]
    return optics["sigma_r_per_m"], optics["sigma_g_per_m"], optics["sigma_b_per_m"]


class ParticleOpticsTests(unittest.TestCase):
    def test_shipped_retune_matches_the_cohort_bands(self) -> None:
        # Observed extrema rounded outwards at a nominal 1/3 m cell. Both
        # endpoints are constrained so a flattened cohort cannot pass.
        expected_bands = {
            "L": ((0.096, 0.098), (0.260, 0.261)),
            "M": ((0.199, 0.201), (0.312, 0.313)),
            "H": ((0.273, 0.274), (0.319, 0.321)),
        }
        groups: dict[str, list[float]] = {tier: [] for tier in expected_bands}
        population = []
        self.assertEqual(len(COHORT), 60)
        self.assertEqual(SINKS, {"bedrock", "masonry"})
        for key in sorted(RETUNE_COHORT):
            with self.subTest(material=key):
                red, green, blue = extinction(PACK / material_path(key), key)
                self.assertEqual((green, blue), (red, red))
                if key in SINKS:
                    self.assertEqual(red, 64.0)
                else:
                    self.assertGreater(red, 0.0)
                    population.append(red)
                    groups[COHORT[key]].append(-math.expm1(-red * NOMINAL_CELL_METRES))

        for tier, opacities in groups.items():
            for actual, (low, high) in zip((min(opacities), max(opacities)), expected_bands[tier], strict=True):
                with self.subTest(tier=tier, low=low, high=high):
                    self.assertLessEqual(low, actual)
                    self.assertLessEqual(actual, high)
        self.assertGreaterEqual(max(population) / min(population), 3.78)

    def test_retune_writes_only_the_cohort_and_is_idempotent(self) -> None:
        # Keep all real out-of-cohort pack documents and exercise each
        # writer branch with a texture-free cohort row for a fast, isolated run.
        cohort_paths = {material_path(key) for key in RETUNE_COHORT}
        protected = {
            path.relative_to(PACK): path.read_bytes()
            for path in PACK.rglob("*.toml")
            if path.relative_to(PACK) not in cohort_paths
        }
        self.assertIn(material_path("lab_glass"), protected)
        self.assertIn(material_path("water"), protected)
        self.assertIn(material_path("ice"), protected)

        selected = {"lab_wall", "sand", "bedrock"}
        before = dict(protected)
        for key in selected:
            path = material_path(key)
            lines = (PACK / path).read_text(encoding="utf-8").splitlines(keepends=True)
            # Force a real update and avoid texture reads in the test fixture.
            before[path] = "".join(
                "sigma_r_per_m = 0.01\n" if line.startswith("sigma_r_per_m =") else line
                for line in lines
                if not line.startswith("albedo_texture =")
            ).encode("utf-8")

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for path, content in before.items():
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_bytes(content)

            def snapshot() -> dict[Path, bytes]:
                return {
                    path.relative_to(root): path.read_bytes()
                    for path in root.rglob("*.toml")
                }

            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(MIGRATION["retune"](root, write=True), 0)
                after = snapshot()
                self.assertEqual(after.keys(), before.keys())
                self.assertEqual(
                    {path for path in before if before[path] != after[path]},
                    {material_path(key) for key in selected},
                )
                self.assertEqual(MIGRATION["retune"](root, write=True), 0)
                self.assertEqual(snapshot(), after)


if __name__ == "__main__":
    unittest.main()
