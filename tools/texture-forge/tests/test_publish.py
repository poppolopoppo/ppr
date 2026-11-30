import hashlib
import json
import os
import subprocess
from pathlib import Path

import pytest

from forge.cli import main
from forge.publish import receipt
from forge.publish.receipt import Entry
from forge.publish.recover import resume, rollback
from forge.publish.stage import _commit, _locked, _stage
from test_all import ENCODER_STUB, MEASURE_STUB, _stub
from test_encode import cook_args


def stage(pack, changes):
    receipt.require_no_pending(pack)
    with _locked(pack) as directory:
        return _stage(pack, directory, changes)


def commit(pack, transaction):
    with _locked(pack) as directory:
        _commit(pack, directory, transaction)


def _digest(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


@pytest.fixture
def git_pack(tmp_path):
    pack = tmp_path / "pack"
    (pack / "textures").mkdir(parents=True)
    sources = {
        "pack.toml": b'schema_version = 1\npack_id = "scratch"\n',
        "textures/stone.dds": b"old payload",
        "textures/stone.toml": b"old descriptor",
        "textures/old.png": b"superseded payload",
        "unrelated.txt": b"baseline unrelated",
    }
    for name, content in sources.items():
        (pack / name).write_bytes(content)

    def git(*args):
        return subprocess.run(["git", "-C", str(tmp_path), *args], check=True, capture_output=True)

    git("init", "-q")
    git("add", "pack")
    git("-c", "user.name=Forge Test", "-c", "user.email=forge@example.test",
        "-c", "commit.gpgsign=false", "-c", f"core.hooksPath={tmp_path / 'no-hooks'}", "commit", "-qm", "baseline")
    return pack, sources, git("rev-parse", "HEAD").stdout.decode().strip()


def test_receipt_round_trip_sorts_paths_and_uses_the_wire_schema(git_pack):
    pack, _, head = git_pack
    addition = Entry("textures/stone_n.dds", None, _digest(b"new payload"))
    removal = Entry("textures/old.png", _digest(b"superseded payload"), None)
    receipt.write(pack, head, [addition, removal])

    pending = receipt.read(pack)
    assert pending.baseline_head == head
    assert pending.entries == (removal, addition)
    assert json.loads((pack / ".forge-pending.json").read_bytes()) == {
        "schema_version": 1, "baseline_head": head, "entries": [
            {"path": removal.path, "before_sha256": removal.before_sha256, "after_sha256": None},
            {"path": addition.path, "before_sha256": None, "after_sha256": addition.after_sha256},
        ],
    }
    receipt.clear(pack)
    assert not (pack / ".forge-pending.json").exists()


def test_second_write_and_staging_refuse_pending_receipt(git_pack):
    pack, _, head = git_pack
    pending = pack / ".forge-pending.json"
    entry = Entry("textures/stone.dds", _digest(b"old payload"), _digest(b"new payload"))
    receipt.write(pack, head, [entry])
    before = pending.read_bytes()

    with pytest.raises(ValueError, match="pending receipt"):
        receipt.write(pack, head, [entry])
    with pytest.raises(ValueError, match="pending receipt"):
        stage(pack, {"textures/foo.dds": b"another candidate"})
    assert pending.read_bytes() == before


@pytest.mark.parametrize("relative", ["../escape.dds", "/absolute.dds", "textures/../x.dds", "C:\\escape.dds"])
def test_escaping_receipt_paths_are_rejected(git_pack, relative):
    pack, _, head = git_pack
    with pytest.raises(ValueError, match="pack-relative"):
        receipt.write(pack, head, [Entry(relative, None, _digest(b"new payload"))])
    assert not (pack / ".forge-pending.json").exists()


def test_duplicate_receipt_paths_are_rejected(git_pack):
    pack, _, head = git_pack
    entry = Entry("textures/stone.dds", None, _digest(b"new payload"))
    with pytest.raises(ValueError, match="duplicate.*stone.dds"):
        receipt.write(pack, head, [entry, entry])


@pytest.mark.parametrize("symlink_parent", [True, False])
def test_symlinked_destinations_are_rejected(git_pack, symlink_parent):
    pack, sources, head = git_pack
    if symlink_parent:
        link = pack / "linked"
        link.symlink_to(pack / "textures", target_is_directory=True)
        relative = "linked/stone.dds"
    else:
        link = pack / "textures/alias.dds"
        link.symlink_to(pack / "textures/stone.dds")
        relative = link.relative_to(pack).as_posix()

    with pytest.raises(ValueError, match="symlink"):
        receipt.write(pack, head, [Entry(relative, None, _digest(b"new payload"))])
    assert (pack / "textures/stone.dds").read_bytes() == sources["textures/stone.dds"]


def test_staging_refuses_dirty_destination_without_installing_anything(git_pack):
    pack, sources, _ = git_pack
    descriptor = pack / "textures/stone.toml"
    descriptor.write_bytes(b"uncommitted edit")

    with pytest.raises(ValueError, match="stone.toml.*baseline"):
        stage(pack, {"textures/stone.dds": b"new payload", "textures/stone.toml": b"new descriptor"})
    assert (pack / "textures/stone.dds").read_bytes() == sources["textures/stone.dds"]
    assert descriptor.read_bytes() == b"uncommitted edit"
    assert not (pack / ".forge-pending.json").exists()


def _interrupt_between_renames(pack, monkeypatch, changes):
    transaction = stage(pack, changes)
    replace = os.replace

    def fail_descriptor(source, target):
        if Path(target) == pack / "textures/stone.toml":
            raise OSError("injected interruption")
        return replace(source, target)

    with monkeypatch.context() as interrupt:
        interrupt.setattr(os, "replace", fail_descriptor)
        with pytest.raises(OSError, match="injected interruption"):
            commit(pack, transaction)
    assert (pack / "textures/stone.dds").read_bytes() == changes["textures/stone.dds"]
    assert (pack / "textures/stone.toml").read_bytes() == b"old descriptor"
    return receipt.read(pack)


@pytest.mark.parametrize("recover", [resume, rollback], ids=["resume", "rollback"])
def test_interrupted_commit_recovers_only_listed_paths(git_pack, monkeypatch, recover):
    pack, sources, head = git_pack
    changes = {
        "textures/stone.dds": b"new payload", "textures/stone.toml": b"new descriptor",
        "textures/extra.dds": b"added payload", "textures/old.png": None,
        "pack.toml": sources["pack.toml"],
    }
    pending = _interrupt_between_renames(pack, monkeypatch, changes)
    assert pending.baseline_head == head
    assert {entry.path for entry in pending.entries} == set(changes) - {"pack.toml"}
    extra = pack / "extra.txt"
    extra.write_bytes(b"untracked unrelated")
    (pack / "unrelated.txt").write_bytes(b"edited unrelated")

    recover(pack)
    for relative, after in changes.items():
        path = pack / relative
        expected = after if recover is resume else sources.get(relative)
        if expected is None:
            assert not path.exists()
        else:
            assert path.read_bytes() == expected
    assert extra.read_bytes() == b"untracked unrelated"
    assert (pack / "unrelated.txt").read_bytes() == b"edited unrelated"
    assert not (pack / ".forge-pending.json").exists()


@pytest.mark.parametrize("recover", [resume, rollback], ids=["resume", "rollback"])
def test_recovery_refuses_unrecognized_bytes_before_installing(git_pack, monkeypatch, recover):
    pack, _, _ = git_pack
    changes = {"textures/stone.dds": b"new payload", "textures/stone.toml": b"new descriptor"}
    _interrupt_between_renames(pack, monkeypatch, changes)
    (pack / "textures/stone.toml").write_bytes(b"unrecognized")

    with pytest.raises(ValueError, match="stone.toml.*unrecognized|unrecognized.*stone.toml"):
        recover(pack)
    assert (pack / "textures/stone.dds").read_bytes() == changes["textures/stone.dds"]
    assert (pack / "textures/stone.toml").read_bytes() == b"unrecognized"
    assert (pack / ".forge-pending.json").is_file()


def test_rollback_validates_even_already_restored_paths_against_git(git_pack):
    pack, _, head = git_pack
    payload = pack / "textures/stone.dds"
    payload.write_bytes(b"uncommitted bytes that the receipt claims are baseline")
    entry = Entry("textures/stone.dds", _digest(payload.read_bytes()), _digest(b"new payload"))
    receipt.write(pack, head, [entry])

    with pytest.raises(ValueError, match="stone.dds.*baseline"):
        rollback(pack)
    assert (pack / ".forge-pending.json").is_file()


def test_receipt_survives_a_post_install_hash_mismatch(git_pack, monkeypatch):
    pack, _, _ = git_pack
    payload = pack / "textures/stone.dds"
    transaction = stage(pack, {"textures/stone.dds": b"new payload"})
    replace = os.replace

    def corrupt_installed(source, target):
        replace(source, target)
        if Path(target) == payload:
            payload.write_bytes(b"unexpected bytes")

    monkeypatch.setattr(os, "replace", corrupt_installed)
    with pytest.raises(ValueError, match="stone.dds.*installed hash"):
        commit(pack, transaction)
    assert (pack / ".forge-pending.json").is_file()


def test_commit_installs_payloads_then_descriptors_then_removals_then_manifest(git_pack, monkeypatch):
    pack, _, _ = git_pack
    changes = {
        "pack.toml": b"new pack manifest", "textures/old.png": None,
        "textures/stone.toml": b"new descriptor", "textures/stone.dds": b"new payload",
    }
    transaction = stage(pack, changes)
    seen = []
    replace, unlink = os.replace, Path.unlink

    def observe_replace(source, target):
        target = Path(target)
        if target.is_relative_to(pack) and target.relative_to(pack).as_posix() in changes:
            seen.append(target.relative_to(pack).as_posix())
            assert (pack / ".forge-pending.json").is_file()
        return replace(source, target)

    def observe_unlink(path, *args, **kwargs):
        if path == pack / "textures/old.png":
            seen.append("textures/old.png")
        return unlink(path, *args, **kwargs)

    monkeypatch.setattr(os, "replace", observe_replace)
    monkeypatch.setattr(Path, "unlink", observe_unlink)
    commit(pack, transaction)

    assert seen == ["textures/stone.dds", "textures/stone.toml", "textures/old.png", "pack.toml"]
    assert all((pack / path).read_bytes() == data for path, data in changes.items() if data is not None)
    assert not (pack / ".forge-pending.json").exists()


@pytest.mark.parametrize("damage", [None, "missing report", "gate version", "dds", "descriptor", "source",
                                   "measurer", "dangling removal"])
def test_cli_publishes_only_the_exact_validated_candidate(fixture_pack, cook_args, capsys, damage):
    pack = fixture_pack
    root = pack.parent
    encoder = _stub(root / "encode", ENCODER_STUB)
    measure = _stub(root / "measure", MEASURE_STUB)
    assert main([*cook_args, "--encoder", str(encoder)]) == 0

    def git(*args):
        subprocess.run(["git", "-C", str(root), "-c", "user.name=Forge Test",
                        "-c", "user.email=forge@example.test", "-c", "commit.gpgsign=false",
                        "-c", "core.hooksPath=/dev/null", *args], check=True, capture_output=True)

    git("init", "-q")
    git("add", pack.name)
    git("commit", "-qm", "baseline")
    candidates = root / "candidates"
    (candidates / "textures").mkdir(parents=True)
    for source in (root / "cooked/textures").glob("*.dds"):
        (candidates / "textures" / source.name).write_bytes(source.read_bytes())

    common = ["--repo-root", str(root), "--pack-root", str(pack)]
    candidate_args = ["--candidate-dir", str(candidates)]
    qa = root / "qa.json"
    qa_args = ["--qa-report", str(qa)]
    validate = ["validate", *common, "--generated-dir", "generated", "--measure", str(measure),
                *candidate_args, *qa_args]
    publish = ["publish", *common, *candidate_args, *qa_args]
    assert main(validate) == 0
    assert qa.is_file()
    capsys.readouterr()

    if damage == "missing report":
        qa.unlink()
    elif damage == "gate version":
        payload = json.loads(qa.read_bytes())
        payload["publication"]["gate_version"] = "earlier"
        qa.write_text(json.dumps(payload))
    elif damage == "dds":
        (candidates / "textures/stone.dds").write_bytes(b"changed DDS")
    elif damage == "descriptor":
        descriptor = pack / "textures/colour.toml"
        descriptor.write_bytes(descriptor.read_bytes() + b"\n# changed descriptor\n")
    elif damage == "source":
        (root / "generated/textures/stone.png").write_bytes(b"changed source")
    elif damage == "measurer":
        measure.write_text(MEASURE_STUB + "\n# changed executable\n")
    elif damage == "dangling removal":
        publish += ["--remove", "textures/colour.toml"]

    before = {path.relative_to(pack): path.read_bytes() for path in pack.rglob("*") if path.is_file()}
    status = main(publish)
    if damage is None:
        assert status == 0, capsys.readouterr().err
        for source in (candidates / "textures").glob("*.dds"):
            assert (pack / "textures" / source.name).read_bytes() == source.read_bytes()
    else:
        assert status != 0
        assert {path.relative_to(pack): path.read_bytes() for path in pack.rglob("*") if path.is_file()} == before
        assert not (pack / ".forge-stage").exists()


def test_cli_recovers_pending_scratch_pack(git_pack, monkeypatch):
    pack, _, _ = git_pack
    _interrupt_between_renames(pack, monkeypatch,
                               {"textures/stone.dds": b"new payload", "textures/stone.toml": b"new descriptor"})

    assert main(["recover", "--rollback", "--repo-root", str(pack.parent), "--pack-root", str(pack)]) == 0
    assert (pack / "textures/stone.dds").read_bytes() == b"old payload"


def test_generate_refuses_pending_pack_before_reading_descriptors(git_pack, capsys):
    pack, _, head = git_pack
    receipt.write(pack, head, [Entry("textures/test.dds", None, _digest(b"new payload"))])
    output = pack.parent / "generated"

    assert main(["generate", "--repo-root", str(pack.parent), "--pack-root", str(pack),
                 "--mode", "procedural", "--output-dir", str(output)]) != 0
    assert "pending receipt" in capsys.readouterr().err
    assert not output.exists()
