"""`forge compare` variant resolution and review-directory layout."""

import json
import shutil
from pathlib import Path

import numpy as np
import pytest
from PIL import Image

from forge import compare
from forge.cli import main
from forge.cook.dds import DXGI, header


def test_default_variants_are_the_three_review_schedules():
    variants = compare.resolve_variants(None)
    assert [(v.label, v.profile, v.steps, v.guidance, v.strength) for v in variants] == [
        ("turbo-3step", "turbo", 3, 0.7, None),
        ("turbo-4step", "turbo", 4, 1.0, None),
        ("base-24step", "sdxl-base", 24, 4.0, None),
    ]


def test_variant_selection_keeps_order_and_rejects_unknown_labels():
    assert [v.label for v in compare.resolve_variants(["base-24step", "turbo-3step"])] == [
        "base-24step", "turbo-3step"]
    with pytest.raises(ValueError, match="unknown variant 'turbo-9step'"):
        compare.resolve_variants(["turbo-9step"])


def test_compare_on_the_fixture_pack_writes_the_review_layout(fixture_pack, tmp_path):
    repo = fixture_pack.parent
    out = tmp_path / "review"
    args = ["compare", "--repo-root", str(repo), "--pack-root", str(fixture_pack),
            "--out", str(out), "--mode", "procedural",
            "--asset", "glow_rock", "--asset", "dark_rock"]

    assert main(args) == 0

    labels = ["turbo-3step", "turbo-4step", "base-24step"]
    for asset in ("glow_rock", "dark_rock"):
        for label in labels:
            assert (out / "raw" / f"{asset}__{label}.png").is_file()
            assert (out / "finished" / f"{asset}__{label}.png").is_file()
            assert (out / "tiles" / f"{asset}__{label}.png").is_file()
        assert (out / "compare" / f"{asset}.png").is_file()

    with Image.open(out / "raw" / "glow_rock__turbo-3step.png") as raw, \
            Image.open(out / "finished" / "glow_rock__turbo-3step.png") as finished, \
            Image.open(out / "tiles" / "glow_rock__turbo-3step.png") as tile:
        assert raw.size == (512, 512)                 # the pre-finish anchor
        assert finished.size == (256, 256)            # the exported source
        assert tile.size == (256 * 2 * 3, 256 * 2 * 3)  # 3x3 repeat at 2x nearest

    # the 3x3 tile has no phase roll: its quadrants are identical
    with Image.open(out / "tiles" / "glow_rock__turbo-3step.png") as tile:
        pixels = tile.convert("RGB")
        step = pixels.width // 3
        left = pixels.crop((0, 0, step, step))
        right = pixels.crop((step, 0, 2 * step, step))
        assert left.tobytes() == right.tobytes()

    with Image.open(out / "compare" / "glow_rock.png") as sheet:
        assert sheet.width == compare.LABEL_WIDTH + 3 * compare.CELL
        assert sheet.height == 34 + 3 * (compare.CELL + compare.GAP)

    readme = (out / "README.md").read_text(encoding="utf-8")
    assert "| variant | profile | repo | revision | steps | guidance | strength | seed |" in readme
    for label, profile, steps, guidance in (
            ("turbo-3step", "turbo", 3, "0.7"),
            ("turbo-4step", "turbo", 4, "1"),
            ("base-24step", "sdxl-base", 24, "4")):
        assert f"| {label} | {profile} |" in readme
        assert f"| {steps} | {guidance} |" in readme
    assert "`glow_rock` (stem `stone`, family `stone`): turbo-3step=0.35, turbo-4step=0.35, base-24step=0.35" in readme
    assert "stabilityai/stable-diffusion-xl-base-1.0" in readme


def test_compare_requires_a_fresh_output_directory(fixture_pack, tmp_path, capsys):
    out = tmp_path / "review"
    out.mkdir()
    (out / "stale.txt").write_text("x")

    status = main(["compare", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
                   "--out", str(out), "--mode", "procedural", "--asset", "glow_rock"])

    assert status == 1
    assert "absent or an empty scratch directory" in capsys.readouterr().err


def test_compare_reports_an_unknown_asset(fixture_pack, tmp_path, capsys):
    status = main(["compare", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
                   "--out", str(tmp_path / "review"), "--mode", "procedural",
                   "--asset", "missing"])

    assert status == 1
    assert "missing: unknown material or background asset" in capsys.readouterr().err


def test_compare_captures_the_authored_iron_base(fixture_pack):
    repo = fixture_pack.parent
    scripts = repo / "scripts"
    scripts.mkdir()
    original = Path(__file__).resolve().parents[3] / "scripts/Generate-WorldgenAssets.py"
    shutil.copyfile(original, scripts / original.name)
    descriptor = fixture_pack / "textures" / "colour.toml"
    descriptor.write_text(descriptor.read_text().replace("stone.dds", "iron.dds"))
    out = repo / "review"

    assert main(["compare", "--repo-root", str(repo), "--pack-root", str(fixture_pack),
                 "--out", str(out), "--mode", "procedural",
                 "--asset", "glow_rock", "--variant", "turbo-4step"]) == 0
    with Image.open(out / "raw/glow_rock__turbo-4step.png") as raw:
        assert raw.size == (512, 512)
        assert np.ptp(np.asarray(raw)) > 0


def test_play_scale_reads_cooked_tail_and_writes_colour_and_grayscale(fixture_pack):
    def bc7(rgba):
        # One mode-6 block with equal endpoints and zero indices.
        bits = 1 << 6
        for i, value in enumerate(rgba):
            bits |= (value // 2) << (7 + 14 * i)
            bits |= (value // 2) << (14 + 14 * i)
        return bits.to_bytes(16, "little")

    textures = fixture_pack / "textures"
    (textures / "stone.dds").write_bytes(header(DXGI["colour"], 4, 4) + bc7((192, 192, 192, 254)) * 3)
    (textures / "stone_n.dds").write_bytes(header(DXGI["normal"], 4, 4) + (bytes([128, 128]) + bytes(6)) * 6)
    (textures / "arh_stone.dds").write_bytes(
        header(DXGI["surface"], 4, 4) + bc7((254, 128, 128, 254)) * 2 + bc7((254, 64, 128, 254)))
    material = fixture_pack / "materials/glow_rock.toml"
    material.write_text(material.read_text().replace("emissive_strength = 2.0", "emissive_strength = 0.0")
                        + "\nroughness = 0.4\n")

    out = fixture_pack.parent / "play-scale"
    args = ["compare", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
            "--out", str(out), "--asset", "glow_rock", "--play-scale"]
    assert main(args) == 0
    record = json.loads((out / "play-scale.json").read_bytes())
    assert record["period_pixels"] == [18, 37]
    assert record["materials"]["glow_rock"]["roughness_p50"] == {"18": 0.8, "37": 0.8}
    with Image.open(out / "play-scale.png") as sheet:
        pixels = np.asarray(sheet)
    col = pixels[35:140, 140:220]
    gray = pixels[152:256, 140:220]
    assert np.median(col[..., 0]) > np.median(col[..., 2])
    np.testing.assert_array_equal(gray[..., 0], gray[..., 2])


def _add_background(pack: Path, stem: str, role: str = "colour") -> None:
    (pack / "textures" / f"{stem}.toml").write_text(
        f'schema_version = 1\nsource = "textures/{stem}.dds"\nrole = "{role}"\n', encoding="utf-8")
    with (pack / "pack.toml").open("a", encoding="utf-8") as manifest:
        manifest.write(f'\n[assets.{stem}]\nkind = "image.texture"\ndescriptor = "textures/{stem}.toml"\n')


def _background_structure(repo: Path, stem: str = "background_frontier_distant") -> None:
    structure = repo / "tools/texture-forge/authoring/structure"
    (structure / "backgrounds").mkdir(parents=True, exist_ok=True)
    stencil = np.tile(np.arange(512, dtype=np.uint8), (512, 1))
    Image.fromarray(stencil).save(structure / "backgrounds" / f"{stem}_alpha.png")
    (structure / "calibration.toml").write_text(
        "[background_luminance]\n"
        f"{stem} = [0.600, 0.610, 0.620, 0.630, 0.640, 0.650, 0.660]\n", encoding="utf-8")


def test_compare_accepts_a_background_colour_stem(fixture_pack, tmp_path):
    repo = fixture_pack.parent
    stem = "background_frontier_distant"
    _add_background(fixture_pack, stem)
    _background_structure(repo, stem)
    out = tmp_path / "review"

    assert main(["compare", "--repo-root", str(repo), "--pack-root", str(fixture_pack),
                 "--out", str(out), "--mode", "procedural",
                 "--asset", "glow_rock", "--asset", stem]) == 0

    labels = ["turbo-3step", "turbo-4step", "base-24step"]
    for asset in ("glow_rock", stem):
        for label in labels:
            assert (out / "raw" / f"{asset}__{label}.png").is_file()
            assert (out / "finished" / f"{asset}__{label}.png").is_file()
            assert (out / "tiles" / f"{asset}__{label}.png").is_file()
        with Image.open(out / "compare" / f"{asset}.png") as sheet:
            assert sheet.size == (compare.LABEL_WIDTH + 3 * compare.CELL,
                                  34 + 3 * (compare.CELL + compare.GAP))

    with Image.open(out / "raw" / f"{stem}__base-24step.png") as raw:
        assert raw.size == (1024, 1024) and raw.mode == "RGB"
    with Image.open(out / "finished" / f"{stem}__base-24step.png") as finished:
        pixels = np.asarray(finished.convert("RGBA"))
        assert pixels.shape == (1024, 1024, 4)
        # the production finish writes one value to all three channels
        assert np.array_equal(pixels[..., 0], pixels[..., 1])
        assert np.array_equal(pixels[..., 1], pixels[..., 2])
        from forge.channels.albedo import _wrap_resize
        with Image.open(repo / "tools/texture-forge/authoring/structure/backgrounds" / f"{stem}_alpha.png") as stencil:
            assert np.array_equal(pixels[..., 3],
                                  _wrap_resize(np.asarray(stencil), 1024, Image.Resampling.BICUBIC))
    with Image.open(out / "tiles" / f"{stem}__base-24step.png") as tile:
        assert tile.size == (1024 * 2 * 3, 1024 * 2 * 3)

    readme = (out / "README.md").read_text(encoding="utf-8")
    assert f"- `{stem}` (background stem, colour): turbo-3step=txt2img" in readme
    assert "- `glow_rock` (stem `stone`, family `stone`): turbo-3step=0.35" in readme


def test_compare_rejects_a_non_colour_background_stem(fixture_pack, tmp_path, capsys):
    stem = "background_frontier_normal"
    _add_background(fixture_pack, stem, role="normal")

    status = main(["compare", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
                   "--out", str(tmp_path / "review"), "--mode", "procedural", "--asset", stem])

    assert status == 1
    assert f"{stem}: no registered colour background texture" in capsys.readouterr().err
    assert not (tmp_path / "review").exists()
