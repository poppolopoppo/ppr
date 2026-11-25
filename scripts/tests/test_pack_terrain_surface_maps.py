from __future__ import annotations

import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest

from PIL import Image


SCRIPT = Path(__file__).resolve().parents[1] / "pack_terrain_surface_maps.py"
MANIFEST = """schema_version = 1
pack_id = "test"

[assets.stone]
kind = "image.texture"
descriptor = "textures/albedo.toml"

[assets.solid]
kind = "sim.material"
descriptor = "materials/solid.toml"

[assets.glass]
kind = "sim.material"
descriptor = "materials/glass.toml"

[assets.particle]
kind = "sim.material"
descriptor = "materials/particle.toml"
"""


class PackTerrainSurfaceMapsTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.textures = self.root / "textures"
        self.textures.mkdir()
        (self.root / "materials").mkdir()
        (self.root / "pack.toml").write_text(MANIFEST, encoding="utf-8")
        (self.textures / "albedo.toml").write_text('source = "textures/stone.png"\n', encoding="utf-8")
        Image.new("RGBA", (2, 1)).save(self.textures / "stone.png")
        self.material_rows = {}
        for key, representation, alpha in (
            ("solid", "terrain", "opaque"),
            ("glass", "terrain", "blend"),
            ("particle", "particle", "opaque"),
        ):
            row = (
                f'representation = "{representation}"\n[appearance]\n'
                f'albedo_texture = "stone"\ntexture_period_m = 2.0\nalpha_mode = "{alpha}"\n'
                "roughness = 0.4\nmetallic = 0.1\n[appearance.transport]\nsigma_r_per_m = 0.75\n"
            )
            self.material_rows[key] = row.encode()
            (self.root / f"materials/{key}.toml").write_bytes(self.material_rows[key])

        for channel, values in (("ao", (17, 92)), ("roughness", (127, 36)), ("height", (225, 4))):
            image = Image.new("RGBA", (2, 1))
            image.putdata([(*([value] * 3), 3) for value in values])
            image.save(self.textures / f"stone_{channel}.png")

    def run_packer(self, *options: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, str(SCRIPT), *options, str(self.root)], capture_output=True, text=True, check=False
        )

    def snapshot(self) -> dict[Path, bytes]:
        return {path.relative_to(self.root): path.read_bytes() for path in self.root.rglob("*") if path.is_file()}

    def test_packs_exact_scalar_bytes_and_migrates_terrain_aliases_once(self) -> None:
        result = self.run_packer()
        self.assertEqual(result.returncode, 0, result.stderr)

        packed = self.textures / "arh_stone.png"
        with Image.open(packed) as image:
            self.assertEqual((image.size, image.mode), ((2, 1), "RGBA"))
            self.assertEqual(image.tobytes(), bytes((17, 127, 225, 255, 92, 36, 4, 255)))
        self.assertEqual(
            tomllib.loads((self.textures / "arh_stone.toml").read_text(encoding="utf-8")),
            dict(
                schema_version=1, source="textures/arh_stone.png", interpretation="data",
                mip_policy="mitchell", full_chain=True, high_quality=False, preserve_coverage=False, alpha_cutoff=0.5,
            ),
        )
        assets = tomllib.loads((self.root / "pack.toml").read_text(encoding="utf-8"))["assets"]
        self.assertEqual(assets["arh_stone"], dict(kind="image.texture", descriptor="textures/arh_stone.toml"))
        self.assertEqual(len(assets), 5)
        for key, scale in (("solid", 0.05), ("glass", 0.0)):
            updated = tomllib.loads((self.root / f"materials/{key}.toml").read_text(encoding="utf-8"))
            self.assertEqual(updated["appearance"].pop("surface_texture"), "arh_stone")
            self.assertEqual(updated["appearance"].pop("height_scale_m"), scale)
            self.assertEqual(updated, tomllib.loads(self.material_rows[key].decode()))
        self.assertEqual((self.root / "materials/particle.toml").read_bytes(), self.material_rows["particle"])

        before = self.snapshot()
        digest = hashlib.sha256(packed.read_bytes()).digest()
        packed.unlink()
        result = self.run_packer()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(hashlib.sha256(packed.read_bytes()).digest(), digest)
        self.assertEqual(self.snapshot(), before)

    def test_upgrades_only_the_legacy_migration_without_rebaking(self) -> None:
        result = self.run_packer()
        self.assertEqual(result.returncode, 0, result.stderr)
        solid = self.root / "materials/solid.toml"
        original = solid.read_bytes()
        old = original.replace(b"height_scale_m = 0.05", b"height_scale_m = 0.01")
        self.assertNotEqual(original, old)
        solid.write_bytes(old)
        packed = self.textures / "arh_stone.png"
        mtime = packed.stat().st_mtime_ns
        # Existing encoded bytes are outside a TOML-only migration.
        source = self.textures / "stone_height.png"
        source.write_bytes(b"not a PNG")

        result = self.run_packer("--height-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(solid.read_bytes(), original)
        self.assertEqual(packed.stat().st_mtime_ns, mtime)

        solid.write_bytes(original.replace(b"height_scale_m = 0.05", b"height_scale_m = 0.03"))
        snapshot = self.snapshot()
        result = self.run_packer("--height-only")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("conflicting", result.stderr)
        self.assertEqual(self.snapshot(), snapshot)

    def test_invalid_source_fails_before_writing_a_palette_family(self) -> None:
        path = self.textures / "stone_height.png"
        valid = path.read_bytes()
        for failure, size, color, diagnostic in (
            ("missing", None, None, "missing"),
            ("size", (1, 1), (9, 9, 9, 255), "dimensions"),
            ("color", (2, 1), (9, 10, 9, 255), "grayscale"),
        ):
            with self.subTest(failure=failure):
                if size is None:
                    path.unlink()
                else:
                    Image.new("RGBA", size, color).save(path)
                before = self.snapshot()
                result = self.run_packer()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(diagnostic, result.stderr)
                self.assertIn("stone_height.png", result.stderr)
                self.assertEqual(self.snapshot(), before)
                path.write_bytes(valid)

    def test_manifest_over_cap_leaves_pack_unchanged(self) -> None:
        path = self.root / "pack.toml"
        path.write_text(MANIFEST + "#" + " " * (72 * 1024 - len(MANIFEST) - 1), encoding="utf-8")
        before = self.snapshot()
        result = self.run_packer()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("manifest", result.stderr)
        self.assertEqual(self.snapshot(), before)


if __name__ == "__main__":
    unittest.main()
