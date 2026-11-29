import json
import os
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pytest

from forge.cli import main
from forge.cook import dds
from forge.cook.encode import encode
from forge.qa.gates import THRESHOLDS, check
from test_encode import cook_args, native_encoder


@pytest.fixture
def boundary_report():
    scalar = {"mean_error": [0.02] * 4, "bilinear_edge_p99": 0.03, "trilinear_edge_p99": 0.03}
    normal = {"mean_error": [0.02] * 3, "angular_rms": 3, "angular_p99": 8,
              "bilinear_edge_p99": 8, "trilinear_edge_p99": 8, "flat_exact": True}
    return {"assets": {
        "colour": {"role": "colour", "level_count": 1, "levels": [dict(scalar)]},
        "normal": {"role": "normal", "level_count": 1, "levels": [normal]},
        "surface": {"role": "surface", "level_count": 1,
                    "levels": [dict(scalar, tail_green_error=2 / 255, roughness_p99=0.05)]},
    }}


def test_all_roles_accept_exact_spec_boundaries(boundary_report):
    assert check(boundary_report, thresholds=THRESHOLDS) == []


@pytest.mark.parametrize("metric,value", [
    ("mean_error", [0, 0, 0, 0.020001]),
    ("mean_error", [0, 0, 0, float("nan")]),
    ("trilinear_edge_p99", 0.030001),
    ("tail_green_error", 3 / 255),
    ("roughness_p99", 0.050001),
])
def test_over_limit_or_nonfinite_surface_metrics_fail(boundary_report, metric, value):
    boundary_report["assets"]["surface"]["levels"][0][metric] = value
    assert check(boundary_report, thresholds=THRESHOLDS) == [metric]


def test_missing_metric_and_inexact_flat_fail(boundary_report):
    normal = boundary_report["assets"]["normal"]["levels"][0]
    del normal["angular_rms"]
    normal["flat_exact"] = False
    assert set(check(boundary_report, thresholds=THRESHOLDS)) == {"angular_rms", "flat_exact"}


def _validate_args(cook_args, measurement):
    return ["validate", *cook_args[1:], "--measure", str(measurement)]


def _measurement(native_encoder):
    binary = Path(native_encoder)
    return binary.with_name("texture_forge_mips_tests" + binary.suffix)


def _measure_files(native_encoder, source, texture, role, *extra):
    result = subprocess.run([
        os.fspath(_measurement(native_encoder)), "--measure", "--role", role, "--width", "4", "--height", "4",
        "--source-rgba", os.fspath(source), "--dds", os.fspath(texture), *extra,
    ], capture_output=True, check=True)
    return json.loads(result.stdout)


def test_validate_reports_complete_run_and_measures_published_bytes(
    native_encoder, fixture_pack, cook_args, capsys,
):
    assert main(cook_args) == 0
    cooked = fixture_pack.parent / "cooked"
    shutil.copytree(cooked / "textures", fixture_pack / "textures", dirs_exist_ok=True)
    assert main([*_validate_args(cook_args, _measurement(native_encoder)), "--published"]) == 0
    output = capsys.readouterr()
    report = json.loads(output.out)
    assert report["violations"] == []
    assert report["inventory"] == {"expected": 3, "measured": 3}
    assert report["assets"]["rock_albedo"]["alpha_coverage"] == {"reference": 1, "decoded": 1}
    normal = report["assets"]["rock_normal"]
    assert normal["payload_bytes"] == 48
    assert [(level["width"], level["height"]) for level in normal["levels"]] == [(4, 4), (2, 2), (1, 1)]
    assert all(level["flat_exact"] and level["angular_rms"] == 0 for level in normal["levels"])
    assert normal["source_sha256"] and normal["dds_sha256"]
    assert "Mango" in normal["encoder"] and normal["cooker_revision"] == 1


@pytest.mark.parametrize("problem,gate", [
    ("missing DDS", "dds"), ("wrong role", "role"), ("missing reference", "reference"),
    ("missing measurement", "measurement"),
])
def test_validate_fails_closed(native_encoder, fixture_pack, cook_args, capsys, problem, gate):
    assert main(cook_args) == 0
    run = fixture_pack.parent
    candidate = run / "cooked/textures/stone.dds"
    measurement = _measurement(native_encoder)
    if problem == "missing DDS":
        candidate.unlink()
    elif problem == "wrong role":
        candidate.write_bytes(dds.header(98, 4, 4) + candidate.read_bytes()[148:])
    elif problem == "missing reference":
        (run / "generated/textures/stone.png").unlink()
    else:
        measurement = run / "missing-measurement"

    assert main(_validate_args(cook_args, measurement)) != 0
    output = capsys.readouterr()
    assert f"FAIL {gate}" in output.err
    assert gate in json.loads(output.out)["violations"]


def test_native_measures_nonflat_bc5_error_at_texels_and_repeat_edges(native_encoder, tmp_path):
    # BC5 decodes to opposite x slopes on either side of the U seam.
    red = bytes((255, 0)) + sum((x >= 2) << (3 * (y * 4 + x))
                               for y in range(4) for x in range(4)).to_bytes(6, "little")
    neutral = bytes((128, 128)) + bytes(6)
    source, texture = tmp_path / "source.rgba", tmp_path / "normal.dds"
    source.write_bytes(bytes((128, 128, 255, 255)) * 16)
    texture.write_bytes(dds.header(83, 4, 4) + red + neutral + (neutral * 2) * 2)
    base, middle, tail = _measure_files(native_encoder, source, texture, "normal")
    assert not base["flat_exact"]
    assert base["angular_rms"] == pytest.approx(90)
    assert base["bilinear_edge_p99"] > 8 and base["trilinear_edge_p99"] > 8
    assert middle["flat_exact"] and tail["flat_exact"]


def test_native_measures_authored_roughness_with_its_own_tail_reference(native_encoder, tmp_path):
    source, texture = tmp_path / "source.rgba", tmp_path / "surface.dds"
    # Reference green averages to 128; decoded green and its tail are zero.
    source.write_bytes((bytes((0, 0, 0, 0)) * 2 + bytes((0, 255, 0, 0)) * 2) * 4)
    black = np.zeros((4, 4, 4), dtype=np.uint8)
    texture.write_bytes(dds.header(98, 4, 4) + encode(black, role="surface"))

    base, _, tail = _measure_files(native_encoder, source, texture, "arh", "--roughness", "0.25")
    assert base["mean_error"][1] == pytest.approx(0.5)
    assert base["roughness_p99"] == pytest.approx(0.25)
    assert tail["tail_green_error"] == pytest.approx(128 / 255)
