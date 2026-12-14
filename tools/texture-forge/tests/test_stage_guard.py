import subprocess
from pathlib import Path


STAGE_WORLDGEN = Path(__file__).resolve().parents[3] / "cmake" / "StageWorldgen.cmake"


def stage_worldgen(source: Path, build: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [
            "cmake",
            f"-DSOURCE_ROOT={source}",
            f"-DBUILD_ROOT={build}",
            f"-DDEPLOY_ROOT={build / 'worldgen'}",
            "-P",
            str(STAGE_WORLDGEN),
        ],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )


def test_pending_receipt_leaves_previous_deploy_untouched(tmp_path):
    source = tmp_path / "source"
    pack = source / "default"
    pack.mkdir(parents=True)
    (pack / "pack.toml").write_bytes(b"new manifest")
    receipt = pack / ".forge-pending.json"
    receipt.write_bytes(b"{}")

    build = tmp_path / "build"
    deployed = build / "worldgen" / "default"
    deployed.mkdir(parents=True)
    (deployed / "pack.toml").write_bytes(b"old manifest")
    (deployed / "retired.png").write_bytes(b"old payload")

    result = stage_worldgen(source, build)

    assert (deployed / "pack.toml").read_bytes() == b"old manifest"
    assert (deployed / "retired.png").read_bytes() == b"old payload"
    assert result.returncode != 0
    assert receipt.as_posix() in result.stderr.replace("\\", "/")


def test_restaging_keeps_only_default_and_prunes_retired_packs(tmp_path):
    source = tmp_path / "source"
    pack = source / "default"
    (pack / ".forge-stage").mkdir(parents=True)
    (pack / ".forge-stage" / "scratch.dds").write_bytes(b"scratch")
    (pack / "pack.toml").write_bytes(b"manifest")
    (pack / "image.dds").write_bytes(b"cooked payload")
    stylized = source / "stylized"
    stylized.mkdir()
    (stylized / "pack.toml").write_bytes(b"stylized manifest")
    (source / ".forge-pending.json").write_bytes(b"outside the runtime pack")

    build = tmp_path / "build"
    deploy = build / "worldgen"
    deployed = deploy / "default"
    deployed.mkdir(parents=True)
    (deployed / "retired.png").write_bytes(b"retired")
    (deploy / "stylized").mkdir()
    (deploy / "stylized" / "pack.toml").write_bytes(b"previously staged")
    unrelated = build / "unrelated.txt"
    unrelated.write_bytes(b"keep")

    result = stage_worldgen(source, build)

    assert result.returncode == 0, result.stderr
    assert {path.relative_to(deploy).as_posix() for path in deploy.rglob("*")} == {
        "default",
        "default/image.dds",
        "default/pack.toml",
    }
    assert (deployed / "image.dds").read_bytes() == b"cooked payload"
    assert (stylized / "pack.toml").read_bytes() == b"stylized manifest"
    assert unrelated.read_bytes() == b"keep"
