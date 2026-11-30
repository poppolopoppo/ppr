"""`forge compare` variant resolution and review-directory layout."""

import json
from pathlib import Path

import pytest
from PIL import Image

from forge import compare
from forge.cli import main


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
    assert "missing: material has no local colour texture" in capsys.readouterr().err
