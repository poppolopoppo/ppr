import json
import subprocess
from pathlib import Path

import pytest

from forge.cli import main
from forge.cook import dds
from forge.qa.qualification import check_qualification
from test_encode import native_encoder


def _trial_report(role, size, *, seam, spatial=0.0, neutral=True):
    angular = role == "normal"
    lods = [0] if size == 1 else [0, 0.25, 0.5, 0.75]
    axis = {
        "seam": [seam] * (1 if angular else 4),
        "interior": None if size < 16 else [0] * (1 if angular else 4),
        "excess": None if size < 16 else [seam] * (1 if angular else 4),
    }
    trial = {
        "seam_excess": [{"lod": lod, "x": dict(axis), "y": dict(axis)} for lod in lods],
        "absolute_spatial_error": [
            {"lod": lod, "channels": [{"p99": spatial}] * (3 if angular else 4)} for lod in lods
        ],
    }
    if role == "surface":
        trial["neutral_alpha_exact"] = neutral
    return {"assets": {"sample": {"role": role, "levels": [
        {"width": size, "height": size, "metrics_version": 2, "qualification": trial},
    ]}}}


@pytest.mark.parametrize("role,size,limit", [
    ("colour", 8, 0.03), ("colour", 16, 0.010), ("colour", 64, 0.005),
    ("surface", 64, 0.005), ("normal", 8, 8), ("normal", 32, 2), ("normal", 64, 1),
])
def test_seam_qualification_accepts_exact_limit_and_rejects_overage(role, size, limit):
    assert not check_qualification(_trial_report(role, size, seam=limit))
    violations = check_qualification(_trial_report(role, size, seam=limit + 0.000001))
    assert violations and all("seam" in violation for violation in violations)


@pytest.mark.parametrize("role,limit", [("colour", 0.020), ("surface", 0.040)])
def test_spatial_qualification_is_independent_of_seams(role, limit):
    assert not check_qualification(_trial_report(role, 64, seam=0, spatial=limit))
    violations = check_qualification(_trial_report(role, 64, seam=0, spatial=limit + 0.000001))
    assert violations and all("absolute_spatial_error" in violation for violation in violations)


def test_qualification_rejects_nonneutral_surface_alpha():
    violations = check_qualification(_trial_report("surface", 16, seam=0, neutral=False))
    assert len(violations) == 1 and "neutral_alpha_exact" in violations[0]


def test_qualification_does_not_change_validate_exit(monkeypatch, capsys, tmp_path):
    from forge.qa import report

    trial = _trial_report("colour", 1, seam=0, spatial=0.03)
    asset = trial["assets"]["sample"]
    asset["level_count"] = 1
    asset["levels"][0].update(mean_error=[0] * 4, bilinear_edge_p99=0, trilinear_edge_p99=0)
    monkeypatch.setattr(report, "render", lambda *_args, **_kwargs: trial)
    assert main(["validate", "--repo-root", str(tmp_path), "--generated-dir", "generated", "--qualification"]) == 0
    output = capsys.readouterr()
    parsed = json.loads(output.out)
    assert not parsed["violations"] and parsed["qualification_violations"]
    assert "QUALIFICATION" in output.err


def test_native_qualification_reports_boundary_and_spatial_sample_counts(native_encoder, tmp_path):
    binary = Path(native_encoder)
    measure = binary.with_name("texture_forge_mips_tests" + binary.suffix)
    source, texture = tmp_path / "source.rgba", tmp_path / "source.dds"
    pixels = bytes((64, 128, 192, 255)) * (16 * 8)
    source.write_bytes(pixels)
    options = ["--role", "arh", "--width", "16", "--height", "8"]
    payload = subprocess.run([binary, *options], input=pixels, capture_output=True, check=True).stdout
    texture.write_bytes(dds.header(dds.DXGI["surface"], 16, 8) + payload)
    result = subprocess.run([measure, "--measure", *options, "--source-rgba", source, "--dds", texture,
                             "--roughness", "0.3", "--roughness", "0.8"], capture_output=True, check=True)
    levels = json.loads(result.stdout)
    assert all(level["metrics_version"] == 2 for level in levels)
    assert all(level["qualification"]["neutral_alpha_exact"] for level in levels)
    base = levels[0]["qualification"]
    assert [entry["lod"] for entry in base["seam_excess"]] == [0, 0.25, 0.5, 0.75]
    for entry in base["seam_excess"]:
        assert entry["x"]["seam_count"] == 16 and entry["x"]["interior_count"] == 48
        assert entry["y"]["seam_count"] == 32 and entry["y"]["interior_count"] == 0
        assert entry["y"]["interior"] is None and entry["y"]["excess"] is None
    for entry in base["absolute_spatial_error"]:
        assert entry["sample_count"] == 16 * 8 * 5 and len(entry["channels"]) == 4
        assert [row["authored"] for row in entry["roughness_filtered"]] == [0.3, 0.8]
    tail = levels[-1]["qualification"]
    assert [entry["lod"] for entry in tail["absolute_spatial_error"]] == [0]


def _controls(native_encoder, tmp_path, role, pixel):
    encoder = Path(native_encoder)
    measure = encoder.with_name("texture_forge_mips_tests" + encoder.suffix)
    source, output = tmp_path / "source.rgba", tmp_path / "controls"
    rgba = bytes(pixel) * (64 * 64)
    source.write_bytes(rgba)
    options = ["--role", role, "--width", "64", "--height", "64"]
    subprocess.run([measure, "--qualify", output, *options, "--source-rgba", source],
                   capture_output=True, check=True)
    payload = subprocess.run([encoder, *options], input=rgba, capture_output=True, check=True).stdout
    assert (output / "encoded_reference.dds").read_bytes()[dds.HEADER_SIZE:] == payload
    return output


def _control_trial(output, name, role):
    levels = json.loads((output / f"{name}.json").read_bytes())
    return {"assets": {name: {"role": role, "levels": levels}}}


def test_surface_controls_distinguish_wrap_interior_and_alpha(native_encoder, tmp_path):
    output = _controls(native_encoder, tmp_path, "arh", (96, 128, 160, 255))
    identity = _control_trial(output, "reference", "surface")
    assert not check_qualification(identity)

    interior = _control_trial(output, "interior_visible", "surface")
    failures = check_qualification(interior)
    assert failures and all("absolute_spatial_error" in failure for failure in failures)
    levels = interior["assets"]["interior_visible"]["levels"]
    assert any(row["x"]["interior"][0] > 0 for row in levels[0]["qualification"]["seam_excess"])

    seam = _control_trial(output, "seam_visible", "surface")
    assert any("seam_excess" in failure for failure in check_qualification(seam))
    alpha = _control_trial(output, "alpha_mild", "surface")
    assert any("neutral_alpha_exact" in failure for failure in check_qualification(alpha))
    assert dds.parse((output / "green_visible.dds").read_bytes()).dxgi == dds.DXGI["surface"]


def test_normal_control_measures_known_facet_rotation(native_encoder, tmp_path):
    output = _controls(native_encoder, tmp_path, "normal", (128, 128, 255, 255))
    normal_errors = []
    for severity in ("mild", "visible"):
        name = f"facet_{severity}"
        control = _control_trial(output, name, "normal")["assets"][name]
        base = control["levels"][0]["qualification"]["absolute_spatial_error"][0]
        normal_errors.append(base["normal_absolute"]["p99"])
    assert normal_errors == pytest.approx([3, 18], abs=1)
