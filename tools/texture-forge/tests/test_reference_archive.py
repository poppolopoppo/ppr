import hashlib
import json

import pytest


def test_manifest_roundtrip(tmp_path):
    from reference_manifest import verify_manifest, write_manifest

    outputs = {"stylized/textures/rock.png": b"newer", "default/textures/rock.png": b"live"}
    originals = [(origin, f"assets/worldgen/{path}", path)
                 for origin, path in zip(("stash", "live"), outputs)]
    for path, content in outputs.items():
        destination = tmp_path / path
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(content)

    digest = write_manifest(tmp_path, originals)
    manifest = json.loads((tmp_path / "manifest.json").read_bytes())
    assert manifest["files"] == [
        {"origin": origin, "path": original, "archive_path": path, "size": len(outputs[path]),
         "sha256": hashlib.sha256(outputs[path]).hexdigest()}
        for origin, original, path in reversed(originals)
    ]
    assert verify_manifest(tmp_path, digest) == manifest


def test_manifest_rejects_duplicate_rows(tmp_path):
    from reference_manifest import write_manifest

    row = ("live", "assets/worldgen/default/example", "default/example")
    (tmp_path / "default").mkdir()
    (tmp_path / "default/example").write_bytes(b"original")
    with pytest.raises(ValueError, match="duplicate"):
        write_manifest(tmp_path, [row, row])
    assert not (tmp_path / "manifest.json").exists()


@pytest.mark.parametrize("change", ["corrupt", "missing", "extra"])
def test_verifier_rejects_incomplete_or_corrupt_archive(tmp_path, change):
    from reference_manifest import verify_manifest, write_manifest

    path = tmp_path / "default/example"
    path.parent.mkdir()
    path.write_bytes(b"preserved")
    digest = write_manifest(tmp_path, [("live", "assets/worldgen/default/example", "default/example")])
    if change == "corrupt":
        path.write_bytes(b"corrupted")
    elif change == "missing":
        path.unlink()
    else:
        path.with_name("extra").touch()

    with pytest.raises(ValueError, match="inventory|hash mismatch"):
        verify_manifest(tmp_path, digest)
