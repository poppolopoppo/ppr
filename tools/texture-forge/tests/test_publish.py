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


def test_publication_material_and_world_overlays_expand_registered_closure(fixture_pack):
    from forge.qa.report import publication

    pack = fixture_pack
    for name in ("stone", "stone_n", "arh_stone"):
        (pack / "textures" / f"{name}.dds").write_bytes(name.encode())
    manifest_path = pack / "pack.toml"
    manifest_path.write_text(manifest_path.read_text() + '\n[assets.world]\nkind = "sim.world"\n'
                             'descriptor = "worlds/world.toml"\n')
    (pack / "worlds").mkdir()
    world = b'[palette.materials.glow]\nasset = "glow_rock"\nid = 14\n'
    (pack / "worlds/world.toml").write_bytes(world)
    material = (pack / "materials/glow_rock.toml").read_bytes()

    candidate = publication(pack, {"materials/glow_rock.toml": material + b"\n# reviewed\n",
                                   "worlds/world.toml": world + b"\n# reviewed\n"})
    assert candidate.affected == {"rock_albedo", "rock_normal", "arh_stone"}

    with pytest.raises(ValueError, match="registered"):
        publication(pack, {"materials/freeform.toml": material})
    with pytest.raises(ValueError, match="unresolved material"):
        publication(pack, {"worlds/world.toml": world.replace(b"glow_rock", b"missing")})


def test_publication_receipt_cannot_claim_uninstalled_bytes(fixture_pack):
    from forge.qa.report import publication

    pack = fixture_pack
    for name in ("stone", "stone_n", "arh_stone"):
        (pack / "textures" / f"{name}.dds").write_bytes(name.encode())
    paths = {"colour": "textures/stone.dds", "normal": "textures/stone_n.dds",
             "surface": "textures/arh_stone.dds"}
    receipt = {"schema_version": 2, "source_lock_sha256": "1" * 64, "material_assets": {"stone": "glow_rock"},
               "materials": {"stone": {role: {"path": path, "sha256": hashlib.sha256((pack / path).read_bytes()).hexdigest(),
                                               "decision": "exact"} for role, path in paths.items()}}}
    path = "material-maker.provenance.json"
    approved = publication(pack, {path: json.dumps(receipt).encode()})
    assert approved.affected == {"rock_albedo", "rock_normal", "arh_stone"}

    with pytest.raises(ValueError, match="provenance.*hash"):
        publication(pack, {path: json.dumps(receipt).encode(), "textures/stone.dds": b"changed"})


def test_publication_cannot_leave_an_installed_material_maker_receipt_stale(fixture_pack):
    from forge.qa.report import publication

    pack = fixture_pack
    roles = {"colour": "textures/stone.dds", "normal": "textures/stone_n.dds",
             "surface": "textures/arh_stone.dds"}
    for path in roles.values():
        (pack / path).write_bytes(path.encode())
    provenance = {
        "schema_version": 2, "source_lock_sha256": "1" * 64, "material_assets": {"stone": "glow_rock"},
        "materials": {"stone": {
            role: {"path": path, "sha256": _digest((pack / path).read_bytes()), "decision": "exact"}
            for role, path in roles.items()
        }},
    }
    (pack / "material-maker.provenance.json").write_text(json.dumps(provenance))

    assert not publication(pack, {}).affected
    with pytest.raises(ValueError, match="provenance.*hash"):
        publication(pack, {roles["colour"]: b"changed"})

    replacement = {
        **provenance,
        "material_assets": {"dark": "dark_rock"},
        "materials": {"dark": {"colour": provenance["materials"]["stone"]["colour"]}},
    }
    with pytest.raises(ValueError, match="drop installed Material Maker"):
        publication(pack, {"material-maker.provenance.json": json.dumps(replacement).encode()})


@pytest.fixture
def publication_commands(fixture_pack, cook_args):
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
    return validate, publish, candidates, qa, measure


@pytest.mark.parametrize("interrupt_at", ["materials/glow_rock.toml", "pack.toml"])
@pytest.mark.parametrize("action", ["--resume", "--rollback"])
def test_cli_recovers_interrupted_material_maker_overlay(
    fixture_pack, publication_commands, monkeypatch, capsys, interrupt_at, action,
):
    pack = fixture_pack
    root = pack.parent
    validate, publish, candidate, qa, _ = publication_commands
    material = "materials/glow_rock.toml"
    world = "worlds/world.toml"
    provenance = "material-maker.provenance.json"
    roles = {"colour": "textures/stone.dds", "normal": "textures/stone_n.dds",
             "surface": "textures/arh_stone.dds"}
    changes = {
        material: (pack / material).read_bytes() + b"\n# material overlay\n",
        world: b'[palette.materials.glow]\nasset = "glow_rock"\nid = 14\n',
        "pack.toml": (pack / "pack.toml").read_bytes()
        + b'\n[assets.world]\nkind = "sim.world"\ndescriptor = "worlds/world.toml"\n',
        provenance: json.dumps({
            "schema_version": 2, "source_lock_sha256": "1" * 64, "material_assets": {"stone": "glow_rock"},
            "materials": {"stone": {
                role: {"path": path, "sha256": _digest((candidate / path).read_bytes()), "decision": "exact"}
                for role, path in roles.items()
            }},
        }).encode(),
    }
    for path, data in changes.items():
        target = candidate / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    changes.update({path: (candidate / path).read_bytes() for path in roles.values()})
    baseline = {path: (pack / path).read_bytes() if (pack / path).is_file() else None for path in changes}

    assert main(validate) == 0, capsys.readouterr().err
    assert json.loads(qa.read_bytes())["inventory"] == {"expected": 3, "measured": 3}

    replace = os.replace

    def interrupt_install(source, target):
        if Path(target) == pack / interrupt_at:
            raise OSError("injected overlay interruption")
        return replace(source, target)

    with monkeypatch.context() as interrupt:
        interrupt.setattr(os, "replace", interrupt_install)
        assert main(publish) == 1
        assert "injected overlay interruption" in capsys.readouterr().err

    assert {entry.path for entry in receipt.read(pack).entries} == set(changes)
    assert (pack / "pack.toml").read_bytes() == baseline["pack.toml"]
    assert (pack / provenance).read_bytes() == changes[provenance]
    assert (pack / material).read_bytes() == (changes if interrupt_at == "pack.toml" else baseline)[material]
    assert (pack / world).exists() == (interrupt_at == "pack.toml")

    assert main(["recover", action, "--repo-root", str(root), "--pack-root", str(pack)]) == 0
    for path, expected in (changes if action == "--resume" else baseline).items():
        installed = pack / path
        if expected is None:
            assert not installed.exists()
        else:
            assert installed.read_bytes() == expected
    assert not (pack / ".forge-pending.json").exists()


@pytest.mark.parametrize("damage", [None, "missing report", "gate version", "dds", "descriptor", "source",
                                   "measurer", "dangling removal"])
def test_cli_publishes_only_the_exact_validated_candidate(fixture_pack, publication_commands, capsys, damage):
    pack = fixture_pack
    root = pack.parent
    validate, publish, candidates, qa, measure = publication_commands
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


@pytest.fixture
def failing_publication(publication_commands, capsys):
    validate, publish, candidates, qa, measure = publication_commands
    measure.write_text(MEASURE_STUB.replace(
        "    levels.append(level)",
        '''    if width == 4 and role == "normal":
        level["angular_p99"] = 9.0
    if width == 4 and role in ("color", "arh"):
        level["bilinear_edge_p99"] = 0.04
    levels.append(level)''',
    ))

    assert main(validate) == 1
    output = capsys.readouterr()
    raw = json.loads(output.out)
    assert raw["violations"] == ["angular_p99", "bilinear_edge_p99"]
    assert not qa.exists()

    entries = [("rock_normal", "angular_p99", 9.0, 8),
               ("rock_albedo", "bilinear_edge_p99", 0.04, 0.03),
               ("arh_stone", "bilinear_edge_p99", 0.04, 0.03)]
    rows = []
    for asset, metric, value, limit in entries:
        binding = raw["assets"][asset]
        rows.append({"asset": asset, "role": binding["role"], "dds": binding["dds"],
                     "dds_sha256": binding["dds_sha256"], "metric": metric,
                     "mip": 4, "value": value, "limit": limit, "ratio": value / limit})
    exception = qa.with_name("exception.json")
    record = {"gate_names": raw["violations"], "inventory": raw["inventory"], "profile": "turbo",
              "steps": 4, "guidance": 1.0, "seed": 11, "rows": rows}
    exception.write_text(json.dumps(record))
    return validate, publish, candidates, qa, exception, record


def test_cli_approves_and_publishes_exact_exception(fixture_pack, failing_publication, capsys):
    validate, publish, candidates, qa, exception, record = failing_publication
    violations = list(record["gate_names"])
    record["gate_names"].append("trilinear_edge_p99")
    exception.write_text(json.dumps(record))

    option = ["--exception", str(exception)]
    assert main([*validate, *option]) == 0, capsys.readouterr().err
    approved = json.loads(qa.read_bytes())
    assert approved["violations"] == violations
    assert approved["exception"] == {"path": str(exception), "sha256": _digest(exception.read_bytes()),
                                     "gate_names": violations}

    assert main(publish) == 1
    assert "expected a passing QA report" in capsys.readouterr().err
    assert main([*publish, *option]) == 0, capsys.readouterr().err
    assert (fixture_pack / "textures/stone.dds").read_bytes() == (candidates / "textures/stone.dds").read_bytes()


@pytest.mark.parametrize("damage,message", [
    ("foreign hash", "rock_normal: exception DDS hash does not match the candidate"),
    ("unknown asset", "foreign_normal: exception asset is not present in the candidate"),
    ("gate", "exception does not list violating gate angular_p99"),
    ("rows", "rock_normal: exception has no row for angular_p99"),
    ("asset", "arh_stone: exception has no row for bilinear_edge_p99"),
    ("inventory", "exception inventory measured count"),
    ("malformed", "exception row 1"),
    ("outside", "--exception must be a separate JSON file inside repo_root"),
    ("inside", "--exception must be a separate JSON file inside repo_root"),
])
def test_cli_refuses_invalid_exception(failing_publication, capsys, damage, message):
    validate, _, candidates, qa, exception, record = failing_publication
    if damage == "foreign hash":
        record["rows"][0]["dds_sha256"] = "f" * 64
    elif damage == "unknown asset":
        record["rows"][0]["asset"] = "foreign_normal"
    elif damage == "gate":
        record["gate_names"].remove("angular_p99")
    elif damage == "rows":
        record["rows"].pop(0)
    elif damage == "asset":
        record["rows"].pop()
    elif damage == "inventory":
        record["inventory"]["measured"] -= 1
    elif damage == "malformed":
        record["rows"][0]["mip"] = True
    elif damage == "outside":
        exception = qa.parent.parent / f"{qa.parent.name}-exception.json"
    elif damage == "inside":
        exception = candidates / exception.name
    exception.write_text(json.dumps(record))

    assert main([*validate, "--exception", str(exception)]) == 1
    assert message in capsys.readouterr().err
    assert not qa.exists()


@pytest.mark.parametrize("damage,message", [
    ("dds", "stale QA report for this candidate or gate version"),
    ("edited", "exception file changed since validation"),
    ("missing", "exception file is missing"),
    ("other path", "does not match the approved exception path"),
    ("outside", "--exception must be a separate JSON file inside repo_root"),
    ("inside", "--exception must be a separate JSON file inside repo_root"),
])
def test_cli_publish_rechecks_exception_approval(fixture_pack, failing_publication, capsys, damage, message):
    validate, publish, candidates, qa, exception, _ = failing_publication
    assert main([*validate, "--exception", str(exception)]) == 0, capsys.readouterr().err
    capsys.readouterr()
    if damage == "dds":
        path = candidates / "textures/stone.dds"
        path.write_bytes(path.read_bytes() + b"changed")
    elif damage == "edited":
        exception.write_bytes(exception.read_bytes() + b"\n")
    elif damage == "missing":
        exception.unlink()
    else:
        locations = {"other path": qa.with_name("different.json"),
                     "outside": qa.parent.parent / f"{qa.parent.name}-exception.json",
                     "inside": candidates / exception.name}
        target = locations[damage]
        target.write_bytes(exception.read_bytes())
        exception = target

    assert main([*publish, "--exception", str(exception)]) == 1
    assert message in capsys.readouterr().err
    assert not (fixture_pack / ".forge-stage").exists()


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



class _GenerationCandidate:
    def __init__(self, affected: set[str], files: dict[str, bytes]) -> None:
        self.affected = affected
        self.files = files

    def inventory(self) -> dict:
        return {"pack_id": "forge.fixture",
                "files": [{"path": path, "sha256": "0" * 64} for path in sorted(self.files)]}


def _generation_record(tmp_path, seed: int = 11) -> Path:
    path = tmp_path / "generation.json"
    path.write_text(json.dumps({"seed": seed, "recipe_sha256": "a" * 64}), encoding="utf-8")
    return path


def _generation_result(gen: Path) -> dict:
    return {"inventory": {"expected": 1, "measured": 1}, "errors": {}, "assets": {},
            "input_records": [{"path": str(gen), "sha256": "0" * 64}]}


def _generation_payload(candidate, *, assets=None, signed=True, inventory=(1, 1),
                        failures=None, seed: int = 11) -> dict:
    from forge.qa import report

    return {
        "schema_version": 1,
        "kind": "generation-report",
        "cohort": "background",
        "assets": sorted(candidate.affected) if assets is None else assets,
        "generator": {"seed": seed, "model_profile": "turbo", "recipe_sha256": "a" * 64},
        "inventory": {"expected": inventory[0], "measured": inventory[1]},
        "failures": [] if failures is None else failures,
        "disposition": {"signed": signed, "reason": "reviewed at play scale"},
        "publication": candidate.inventory() | {"gate_version": report._gate_version()},
    }


def test_generation_report_accepts_a_signed_cohort(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    path = tmp_path / "report.json"
    path.write_text(json.dumps(_generation_payload(candidate)), encoding="utf-8")
    result = _generation_result(_generation_record(tmp_path))

    assert report.verify_generation_report(path, candidate, result) == {
        "path": str(path), "sha256": report._sha256(path.read_bytes())}


def test_generation_report_rejects_missing_asset(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    path = tmp_path / "report.json"
    path.write_text(json.dumps(_generation_payload(candidate, assets=[])), encoding="utf-8")

    with pytest.raises(ValueError, match="asset coverage"):
        report.verify_generation_report(path, candidate, _generation_result(_generation_record(tmp_path)))


def test_generation_report_requires_a_signed_disposition(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    path = tmp_path / "report.json"
    path.write_text(json.dumps(_generation_payload(candidate, signed=False)), encoding="utf-8")

    with pytest.raises(ValueError, match="signed disposition"):
        report.verify_generation_report(path, candidate, _generation_result(_generation_record(tmp_path)))


def test_generation_report_rejects_a_stale_publication(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    payload = _generation_payload(candidate)
    payload["publication"]["gate_version"] = "stale"
    path = tmp_path / "report.json"
    path.write_text(json.dumps(payload), encoding="utf-8")

    with pytest.raises(ValueError, match="stale"):
        report.verify_generation_report(path, candidate, _generation_result(_generation_record(tmp_path)))


def test_generation_report_rejects_a_generator_mismatch(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    path = tmp_path / "report.json"
    path.write_text(json.dumps(_generation_payload(candidate, seed=12)), encoding="utf-8")

    with pytest.raises(ValueError, match="generator identity"):
        report.verify_generation_report(path, candidate, _generation_result(_generation_record(tmp_path, seed=11)))


def test_generation_report_rejects_unmeasured_failures(tmp_path):
    from forge.qa import report

    candidate = _GenerationCandidate({"background_frontier_distant"}, {"textures/a.dds": b"x"})
    path = tmp_path / "report.json"
    path.write_text(json.dumps(_generation_payload(
        candidate, failures=[{"asset": "background_frontier_distant", "gate": "bilinear_edge_p99",
                              "ratio": 1.0}])), encoding="utf-8")

    with pytest.raises(ValueError, match="failures do not match"):
        report.verify_generation_report(path, candidate, _generation_result(_generation_record(tmp_path)))
