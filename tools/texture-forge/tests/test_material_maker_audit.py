import hashlib
import json
import shutil
from pathlib import Path

import pytest

from forge.cli import main


PACK = Path(__file__).resolve().parents[3] / "assets/worldgen/default"


def _sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _fixture(tmp_path):
    pack = tmp_path / "pack"
    textures = pack / "textures"
    textures.mkdir(parents=True)
    (pack / "pack.toml").write_text("""
pack_id = "audit"
[assets.material_stone]
kind = "sim.material"
descriptor = "stone.toml"
[assets.colour]
kind = "image.texture"
descriptor = "textures/colour.toml"
[assets.alternate]
kind = "image.texture"
descriptor = "textures/alternate.toml"
""")
    (pack / "stone.toml").write_text("""
representation = "terrain"
[appearance]
albedo_texture = "colour"
""")
    for name, file in (("colour", "granite.dds"), ("alternate", "basalt.dds")):
        (textures / f"{name}.toml").write_text(
            f'schema_version = 1\nrole = "colour"\nsource = "textures/{file}"\n'
        )
        shutil.copyfile(PACK / "textures" / file, textures / file)
    shutil.copyfile(PACK / "textures/arh_granite.dds", textures / "arh_stone.dds")
    digest = _sha(textures / "granite.dds")
    lock = tmp_path / "sources.lock.json"
    lock.write_text(json.dumps({
        "schema_version": 1,
        "materials": {
            "stone": {"asset_key": "material_stone", "runtime_roles": {"colour": {"sha256": digest}}},
        },
    }))
    (pack / "material-maker.provenance.json").write_text(json.dumps({
        "schema_version": 2,
        "source_lock_sha256": _sha(lock),
        "materials": {
            "stone": {"colour": {"path": "textures/granite.dds", "sha256": digest, "decision": "exact"}},
        },
    }))
    out = tmp_path / "evidence"
    args = ["audit", "--pack-root", str(pack), "--lock", str(lock), "--out", str(out)]
    return pack, out, args


def test_audit_uses_bindings_and_identifies_an_orphan_surface(tmp_path):
    _, out, args = _fixture(tmp_path)

    assert main(args) == 0

    report = json.loads((out / "audit.json").read_text())
    assert report["status"] == "pass"
    assert report["scope"] == "installed"
    assert report["unregistered_dds"] == ["textures/arh_stone.dds"]
    assert set(report["materials"]["stone"]) == {"colour"}
    assert report["materials"]["stone"]["colour"]["texture"] == "colour"
    preview = out / "preview.html"
    assert report["preview"]["sha256"] == _sha(preview)
    html = preview.read_text(encoding="utf-8")
    data = json.loads(html.split('id="material-data">', 1)[1].split("</script>", 1)[0])
    assert [row["name"] for row in data["materials"]] == ["stone"]


def test_audit_rejects_wrong_binding_even_if_expected_dds_remains_installed(tmp_path, capsys):
    pack, out, args = _fixture(tmp_path)
    (pack / "stone.toml").write_text('representation = "terrain"\n[appearance]\nalbedo_texture = "alternate"\n')

    assert main(args) == 1
    assert "installed binding disagrees with provenance" in capsys.readouterr().err
    assert not (out / "audit.json").exists()


def test_audit_checks_source_archive_bytes(tmp_path, capsys):
    pack, out, args = _fixture(tmp_path)
    archive = tmp_path / "source"
    archive.mkdir()
    graph = archive / "stone.ptex"
    graph.write_text('{"nodes":[{"type":"graph"}]}')
    record = {"path": "stone.ptex", "sha256": _sha(graph)}
    lock = tmp_path / "sources.lock.json"
    source_lock = json.loads(lock.read_text())
    source_lock.update({
        "reference_pack": "pack",
        "evidence": {},
        "graphs": {"117": {"raw": record, "export": record}},
    })
    source_lock["materials"]["stone"].update({
        "record": record, "maps": {"source": record}, "reference_dds": {},
    })
    lock.write_text(json.dumps(source_lock))
    provenance = pack / "material-maker.provenance.json"
    receipt = json.loads(provenance.read_text())
    receipt["source_lock_sha256"] = _sha(lock)
    provenance.write_text(json.dumps(receipt))

    args += ["--source-archive", str(archive)]
    assert main(args) == 0
    assert json.loads((out / "audit.json").read_text())["scope"] == "installed+archive-hashes"

    graph.write_text('{"nodes":[]}')
    assert main(args) == 1
    assert "source archive hash differs" in capsys.readouterr().err


def test_archive_audit_recomputes_installed_pixel_comparison(tmp_path):
    pack, out, args = _fixture(tmp_path)
    archive = tmp_path / "source"
    reference = archive / "reference" / "textures" / "granite.dds"
    reference.parent.mkdir(parents=True)
    shutil.copyfile(pack / "textures/granite.dds", reference)
    record = {"path": "metadata.json", "sha256": hashlib.sha256(b"{}").hexdigest()}
    (archive / "metadata.json").write_bytes(b"{}")
    lock = tmp_path / "sources.lock.json"
    source_lock = json.loads(lock.read_text())
    source_lock.update({"reference_pack": "reference", "evidence": {}, "graphs": {}})
    dds_row = {"path": "textures/granite.dds", "sha256": _sha(reference)}
    source_lock["materials"]["stone"].update({
        "record": record, "maps": {}, "reference_dds": {"granite.dds": dds_row},
        "runtime_roles": {"colour": dds_row},
    })
    lock.write_text(json.dumps(source_lock))
    provenance = pack / "material-maker.provenance.json"
    receipt = json.loads(provenance.read_text())
    receipt["source_lock_sha256"] = _sha(lock)
    provenance.write_text(json.dumps(receipt))

    assert main([*args, "--source-archive", str(archive)]) == 0
    result = json.loads((out / "audit.json").read_text())
    pixels = result["materials"]["stone"]["colour"]["reference_dds_pixels"]
    assert pixels["max_code_delta"] == 0
    assert pixels["different_samples"] == 0


def test_audit_output_does_not_follow_an_existing_report_link(tmp_path):
    pack, out, args = _fixture(tmp_path)
    original = pack / "pack.toml"
    original_hash = _sha(original)
    out.mkdir()
    report = out / "audit.json"
    try:
        report.symlink_to(original)
    except (NotImplementedError, OSError):
        pytest.skip("symlink creation is unavailable")

    assert main(args) == 0
    assert _sha(original) == original_hash
    assert not report.is_symlink()
