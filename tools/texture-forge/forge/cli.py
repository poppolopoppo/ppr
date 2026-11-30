"""Command-line entry point for the PPR texture forge."""

import argparse
import hashlib
import json
import os
import shutil
import sys
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace

from .catalogue import Catalogue
from .cook.arh import build
from .cook.encode import cook
from .diffusion import GenerationMode
from .diffusion.models import DEFAULT_PROFILE, MODEL_PROFILES, profile_of
from .paths import ForgePaths, resolve
from .publish.receipt import require_no_pending
from .publish.recover import resume, rollback
from .publish.stage import publish as install_candidate
from .qa import gates, qualification, report
from .run import _scratch_destination, generate_run

# Pinned snapshot download patterns; the profile owns repo and revision.
MODEL_PATTERNS = ("*.json", "**/*.json", "**/*.fp16.safetensors",
                  "tokenizer/*", "tokenizer_2/*", "scheduler/*")
ENCODER = "texture_forge_encode"
MEASURER = "texture_forge_mips_tests"
BUILD_HINT = ("cmake --preset clang-dev -B out/build/texture-forge -DPPR_BUILD_TEXTURE_FORGE_ENCODER=ON\n"
              "  cmake --build out/build/texture-forge --target {target}")
BOOTSTRAP_HINT = ("python3 -m venv tools/texture-forge/.venv\n"
                  "  tools/texture-forge/.venv/bin/python -m pip install -e 'tools/texture-forge[dev,diffusion]'")


def _absolute(repo_root: Path, path) -> Path:
    return (repo_root / Path(path)).resolve()


def _newest_binary(repo_root: Path, name: str) -> Path | None:
    """Highest-mtime match among out/build/*/tools/texture-forge/encode/<name>."""
    matches = [path for path in (repo_root / "out/build").glob(f"*/tools/texture-forge/encode/{name}")
               if path.is_file()]
    return max(matches, key=lambda path: path.stat().st_mtime) if matches else None


def _resolve_tool(repo_root: Path, explicit, variable: str, name: str) -> Path:
    if explicit is not None:
        found = _absolute(repo_root, explicit)
    elif os.environ.get(variable):
        found = Path(os.environ[variable])
    else:
        found = _newest_binary(repo_root, name)
    if found is not None and not found.is_file() and shutil.which(str(found)):
        found = Path(shutil.which(str(found)))
    if found is None or not found.is_file():
        where = f" at {found}" if found is not None else ""
        raise RuntimeError(f"{name} not found{where}; build it:\n  " + BUILD_HINT.format(target=name))
    return found.resolve()


def _resolve_pack_root(repo_root: Path, explicit) -> Path:
    return _absolute(repo_root, explicit) if explicit is not None else repo_root / "assets/worldgen/default"


def _resolve_model_dir(repo_root: Path, explicit, profile=None) -> Path:
    profile = MODEL_PROFILES[DEFAULT_PROFILE] if profile is None else profile
    if explicit is not None:
        return _absolute(repo_root, explicit)
    if os.environ.get(profile.env_var):
        return Path(os.environ[profile.env_var]).resolve()
    local = repo_root / profile.local_dir
    if (local / "model_index.json").is_file():
        return local
    shared = Path(profile.shared_dir)
    if (shared / "model_index.json").is_file():
        return shared
    return local


def _torch_available() -> bool:
    try:
        import torch  # noqa: F401
    except ImportError:
        return False
    return True


def _ensure_torch(argv: list[str]) -> None:
    """Re-exec under PPR_FORGE_PYTHON when torch is missing, else fail with the bootstrap."""
    if _torch_available():
        return
    candidate = os.environ.get("PPR_FORGE_PYTHON")
    if candidate and Path(candidate).resolve() != Path(sys.executable).resolve():
        os.execv(candidate, [candidate, "-m", "forge.cli", *argv])
    raise RuntimeError(
        f"torch is not importable in {sys.executable}; set PPR_FORGE_PYTHON to an interpreter with torch, "
        "or bootstrap one:\n  " + BOOTSTRAP_HINT)


def _download_model(model_dir: Path, profile=None) -> dict:
    """Fetch the selected profile's pinned snapshot and verify its components."""
    profile = MODEL_PROFILES[DEFAULT_PROFILE] if profile is None else profile
    try:
        import huggingface_hub
    except ImportError as error:
        raise RuntimeError("--download needs huggingface_hub; install the diffusion extras:\n  "
                           + BOOTSTRAP_HINT) from error
    model_dir.mkdir(parents=True, exist_ok=True)
    huggingface_hub.snapshot_download(
        repo_id=profile.repo, revision=profile.revision, local_dir=str(model_dir),
        allow_patterns=list(MODEL_PATTERNS))
    from .diffusion.models import load_model
    try:
        context = load_model(model_dir=model_dir, profile=profile.key)
    except (OSError, ValueError) as error:
        raise RuntimeError(
            f"{model_dir}: the downloaded snapshot does not reproduce the pinned {profile.key} weights "
            f"({error}); remove the directory and retry --download") from error
    return {"repo": profile.repo, "revision": profile.revision,
            "weights_sha256": context.weights_sha256}


def _packed_stems(catalogue: Catalogue, materials: list[str]) -> list[str] | None:
    """Colour stems for the requested materials that have a registered surface."""
    if not materials:
        return None
    surfaces = {key.removeprefix("arh_") for key, binding in catalogue.textures.items()
                if key.startswith("arh_") and binding.role == "surface"}
    stems = catalogue.colour_stems()
    return [stem for stem in dict.fromkeys(stems[ident] for ident in materials) if stem in surfaces]


def _timed(name: str, function):
    started = time.perf_counter()
    try:
        result = function()
    except (OSError, ValueError, KeyError, RuntimeError, ImportError) as error:
        raise RuntimeError(f"{name}: {error}") from error
    print(f"{name:9s} {time.perf_counter() - started:7.1f} s")
    return result


def _all(args: argparse.Namespace, argv: list[str]) -> int:
    """Run generate -> pack -> cook -> validate with discovered tools and paths."""
    repo_root = resolve(repo_root=args.repo_root).repo_root
    pack_root = _resolve_pack_root(repo_root, args.pack_root)
    out = _absolute(repo_root, args.out)
    generated, packed, cooked = out / "generated", out / "packed", out / "cooked"
    mode = GenerationMode(args.mode)
    profile = profile_of(args.model_profile)
    if mode is GenerationMode.cached and profile.key != DEFAULT_PROFILE:
        raise ValueError("--model-profile needs --mode diffusion or procedural; cached anchors are turbo-only")
    model_source = None
    if mode is GenerationMode.diffusion or args.download:
        if mode is GenerationMode.diffusion:
            _ensure_torch(argv)
        model_dir = _resolve_model_dir(repo_root, args.model_dir, profile)
        if not (model_dir / "model_index.json").is_file():
            if not args.download:
                raise RuntimeError(
                    f"no {profile.key} checkpoint at {model_dir}; pass --model-dir, set {profile.env_var}, "
                    "or run with --download to fetch the pinned snapshot")
            model_source = _download_model(model_dir, profile)
    else:
        model_dir = repo_root / profile.local_dir

    encoder = _resolve_tool(repo_root, args.encoder, "TEXTURE_FORGE_ENCODER", ENCODER)
    measure = _resolve_tool(repo_root, args.measure, "TEXTURE_FORGE_MEASURE", MEASURER)
    cache = _absolute(repo_root, args.cache_dir) if args.cache_dir is not None else None

    paths = resolve(repo_root=repo_root, pack_root=pack_root, output_root=generated)
    catalogue = Catalogue.load(paths)

    _timed("generate", lambda: generate_run(
        paths, catalogue, requested=args.material, mode=mode, seed=args.seed, model_dir=model_dir,
        cache_root=cache if cache is not None else repo_root / "tools/texture-forge/output/cache",
        background_feather=args.background_feather, model_source=model_source,
        model_profile=profile.key,
        save_raw=_absolute(repo_root, args.save_raw) if args.save_raw is not None else None,
        backgrounds=args.background))
    _timed("pack", lambda: _pack(SimpleNamespace(
        repo_root=repo_root, pack_root=pack_root, authoring_root=None,
        generated_dir=generated, output_dir=packed,
        stem=[] if args.background else _packed_stems(catalogue, args.material), mask_stem=args.mask_stem)))
    _timed("cook", lambda: _cook(SimpleNamespace(
        repo_root=repo_root, pack_root=pack_root, authoring_root=None,
        generated_dir=generated, packed_dir=packed, output_dir=cooked,
        encoder=encoder, cache_dir=cache, material=args.material, background=args.background)))
    result = _timed("validate", lambda: _validation(SimpleNamespace(
        repo_root=repo_root, pack_root=pack_root, generated_dir=generated, packed_dir=packed,
        cooked_dir=cooked, material=args.material, background=args.background, measure=measure, published=False,
        qualification=False, candidate_dir=None, remove=[], qa_report=None, reuse_qa=None, exception=None)))

    inventory = result["inventory"]
    for kind, message in sorted(result.get("errors", {}).items()):
        print(f"ERROR {kind}: {message}", file=sys.stderr)
    print(f"inventory {inventory['measured']}/{inventory['expected']} measured, "
          f"{len(result['assets'])} assets, {len(result['violations'])} violations")
    for gate in result["violations"]:
        print(f"FAIL {gate}", file=sys.stderr)
    print(f"forge all: {'PASS' if not result['violations'] else 'FAIL'}")
    return int(bool(result["violations"]))


def _compare(args: argparse.Namespace, argv: list[str]) -> int:
    from .compare import resolve_variants, run_compare, sampling_required

    repo_root = resolve(repo_root=args.repo_root).repo_root
    pack_root = _resolve_pack_root(repo_root, args.pack_root)
    out = _absolute(repo_root, args.out)
    paths = resolve(repo_root=repo_root, pack_root=pack_root, output_root=out)
    catalogue = Catalogue.load(paths)
    if args.play_scale:
        from .qa.play_scale import render

        cooked = _absolute(repo_root, args.cooked_dir) if args.cooked_dir is not None else None
        return render(paths, catalogue, assets=args.asset, cooked=cooked, blind=args.blind)
    if args.cooked_dir is not None or args.blind:
        raise ValueError("--cooked-dir and --blind need --play-scale")

    variants = resolve_variants(args.variant)
    mode = GenerationMode(args.mode)

    model_dirs = {}
    if mode is GenerationMode.diffusion and sampling_required(catalogue, args.asset):
        _ensure_torch(argv)
        for variant in variants:
            profile = MODEL_PROFILES[variant.profile]
            if profile.key in model_dirs:
                continue
            model_dir = _resolve_model_dir(repo_root, None, profile)
            if not (model_dir / "model_index.json").is_file():
                if not args.download:
                    raise RuntimeError(
                        f"no {profile.key} checkpoint at {model_dir}; set {profile.env_var}, or run "
                        "with --download to fetch the pinned snapshot")
                _download_model(model_dir, profile)
            model_dirs[profile.key] = model_dir

    return run_compare(paths, catalogue, assets=args.asset, variants=variants,
                       mode=mode, seed=args.seed, model_dirs=model_dirs)


def _pack(args: argparse.Namespace) -> None:
    base = resolve(repo_root=args.repo_root, pack_root=args.pack_root, authoring_root=args.authoring_root)
    generated = (base.repo_root / args.generated_dir).resolve()
    if not generated.is_relative_to(base.repo_root):
        raise ValueError("--generated-dir must be inside repo_root")
    paths = resolve(repo_root=base.repo_root, pack_root=base.pack_root, authoring_root=base.authoring_root,
                    output_root=args.output_dir if args.output_dir is not None else generated.with_name("packed"))
    output = paths.output_root
    _scratch_destination(paths)
    if output.is_relative_to(generated) or generated.is_relative_to(output):
        raise ValueError("--output-dir must be separate from --generated-dir")

    catalogue = Catalogue.load(paths)
    generation = generated / "generation.json"
    run_hash = hashlib.sha256(generation.read_bytes()).hexdigest()
    candidates = build(generated, catalogue, stems=args.stem, mask_stems=args.mask_stem)
    if hashlib.sha256(generation.read_bytes()).hexdigest() != run_hash:
        raise ValueError(f"{generation}: generation record changed while packing")
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-pack-", dir=output.parent) as temporary:
        packed = Path(temporary) / "packed"
        textures = packed / "textures"
        textures.mkdir(parents=True)
        for candidate in candidates:
            (textures / f"{candidate.ident}.png").write_bytes(candidate.png)

        record = {
            "schema_version": 1, "pack_id": catalogue.pack_id, "generation_sha256": run_hash,
            "files": {f"textures/{candidate.ident}.png": hashlib.sha256(candidate.png).hexdigest()
                      for candidate in candidates},
        }
        (packed / "packing.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            output.rmdir()
        packed.rename(output)


def _cook(args: argparse.Namespace) -> None:
    base = resolve(repo_root=args.repo_root, pack_root=args.pack_root, authoring_root=args.authoring_root)
    root = base.repo_root
    generated = (root / args.generated_dir).resolve()
    packed = (root / args.packed_dir).resolve() if args.packed_dir is not None else generated.with_name("packed")
    if not all(path.is_relative_to(root) for path in (generated, packed)):
        raise ValueError("--generated-dir and --packed-dir must be inside repo_root")
    paths = resolve(repo_root=root, pack_root=base.pack_root, authoring_root=base.authoring_root,
                    output_root=args.output_dir if args.output_dir is not None else generated.with_name("cooked"))
    _scratch_destination(paths)
    output = paths.output_root
    if any(output.is_relative_to(path) or path.is_relative_to(output) for path in (generated, packed)):
        raise ValueError("--output-dir must be separate from the input directories")

    cache = (root / args.cache_dir).resolve() if args.cache_dir is not None else None
    protected = (generated, packed, output, paths.pack_root, paths.authoring_root, (root / "assets").resolve())
    if cache is not None and any(cache.is_relative_to(path) or path.is_relative_to(cache) for path in protected):
        raise ValueError("--cache-dir must be separate from the input, output, and runtime asset directories")

    executable = (root / args.encoder).resolve() if args.encoder is not None else None
    catalogue = Catalogue.load(paths)
    selected = (report._bindings(catalogue, tuple(args.material), tuple(args.background))[0]
                if (args.material or args.background) else None)
    cook(generated, packed, output, catalogue, executable=executable, cache_dir=cache, keys=selected)


def _candidate_changes(paths: ForgePaths, args: argparse.Namespace) -> dict[str, bytes | None]:
    changes = {}
    if args.candidate_dir is not None:
        source = (paths.repo_root / args.candidate_dir).resolve()
        if (not source.is_relative_to(paths.repo_root) or not source.is_dir()
                or source.is_relative_to(paths.pack_root) or paths.pack_root.is_relative_to(source)):
            raise ValueError("--candidate-dir must be a scratch directory inside repo_root, separate from the pack")
        for path in sorted(source.rglob("*")):
            if path.is_symlink() or path.resolve() != path:
                raise ValueError(f"{path}: symlinked publication source")
            if not path.is_dir():
                if not path.is_file():
                    raise ValueError(f"{path}: expected a regular publication source")
                changes[path.relative_to(source).as_posix()] = path.read_bytes()

    for relative in args.remove:
        if relative in changes:
            raise ValueError(f"duplicate publication path: {relative}")
        changes[relative] = None
    for relative in changes:
        if relative != "pack.toml" and (
            not relative.startswith("textures/") or Path(relative).suffix not in (".dds", ".png", ".toml")
        ):
            raise ValueError(f"{relative}: expected a pack texture, descriptor, or pack.toml")
    if not changes:
        raise ValueError("publication requires candidate files or explicit --remove paths")
    return changes


def _exception_path(root: Path, args: argparse.Namespace) -> Path | None:
    if args.exception is None:
        return None
    path = _absolute(root, args.exception)
    if (not path.is_relative_to(root) or path.suffix != ".json"
            or (args.candidate_dir is not None and path.is_relative_to(_absolute(root, args.candidate_dir)))):
        raise ValueError("--exception must be a separate JSON file inside repo_root, outside the candidate directory")
    return path


def _generation_report_path(root: Path, args: argparse.Namespace) -> Path | None:
    if getattr(args, "generation_report", None) is None:
        return None
    path = _absolute(root, args.generation_report)
    if (not path.is_relative_to(root) or path.suffix != ".json"
            or (args.candidate_dir is not None and path.is_relative_to(_absolute(root, args.candidate_dir)))):
        raise ValueError(
            "--generation-report must be a separate JSON file inside repo_root, outside the candidate directory")
    return path


def _publish(args: argparse.Namespace) -> None:
    paths = resolve(repo_root=args.repo_root, pack_root=args.pack_root)
    require_no_pending(paths.pack_root)
    exception = _exception_path(paths.repo_root, args)
    generation_report = _generation_report_path(paths.repo_root, args)
    if exception is not None and generation_report is not None:
        raise ValueError("--exception and --generation-report are mutually exclusive")
    install_candidate(paths.pack_root, _candidate_changes(paths, args),
                      _absolute(paths.repo_root, args.qa_report), exception=exception,
                      generation_report=generation_report)


def _validation(args: argparse.Namespace) -> dict:
    base = resolve(repo_root=args.repo_root, pack_root=args.pack_root)
    root = base.repo_root
    generated = (root / args.generated_dir).resolve()
    packed = (root / args.packed_dir).resolve() if args.packed_dir is not None else generated.with_name("packed")
    if not all(path.is_relative_to(root) for path in (generated, packed)):
        raise ValueError("--generated-dir and --packed-dir must be inside repo_root")
    forge = resolve(repo_root=root, pack_root=base.pack_root,
                    output_root=args.cooked_dir if args.cooked_dir is not None else generated.with_name("cooked"))
    measurement = (root / args.measure).resolve() if args.measure is not None else None
    prior = None
    if args.reuse_qa is not None:
        if not args.published:
            raise ValueError("--reuse-qa requires --published")
        prior = json.loads(_absolute(root, args.reuse_qa).read_bytes())
        if not isinstance(prior, dict):
            raise ValueError("--reuse-qa requires a Forge QA report")

    candidate = None
    approval = None
    exception = _exception_path(root, args)
    generation_report = _generation_report_path(root, args)
    if exception is not None and generation_report is not None:
        raise ValueError("--exception and --generation-report are mutually exclusive")
    if args.candidate_dir is not None or args.remove or args.qa_report is not None:
        if args.published:
            raise ValueError("--published cannot be used to approve a publication candidate")
        require_no_pending(forge.pack_root)
        candidate = report.publication(forge.pack_root, _candidate_changes(forge, args))
        approval = (_absolute(root, args.qa_report) if args.qa_report is not None
                    else forge.output_root / "qa.json")
        protected = (forge.pack_root, generated, packed, forge.authoring_root, root / "assets")
        if (not approval.is_relative_to(root) or approval.suffix != ".json"
                or any(approval.is_relative_to(directory) for directory in protected)
                or approval == forge.output_root / "cook.json"
                or (args.candidate_dir is not None and approval.is_relative_to(_absolute(root, args.candidate_dir)))):
            raise ValueError("--qa-report must be a separate scratch JSON file inside repo_root")
        if exception == approval or generation_report == approval:
            raise ValueError("--exception and --generation-report must be separate from --qa-report")
    elif exception is not None or generation_report is not None:
        raise ValueError("--exception and --generation-report require a publication candidate")

    paths = report.ValidationPaths(forge, generated, packed, measurement, args.published, candidate)
    result = report.render(paths, materials=args.material, backgrounds=args.background, prior=prior)
    result["violations"] = gates.check(result, thresholds=gates.THRESHOLDS)
    if args.qualification:
        result["qualification_violations"] = qualification.check_qualification(result)
    if candidate is not None:
        if result["violations"] and exception is not None:
            result["exception"] = report.verify_exception(exception, candidate, result)
        if result["violations"] and generation_report is not None:
            result["generation_report"] = report.verify_generation_report(generation_report, candidate, result)
        if not result["violations"] or "exception" in result or "generation_report" in result:
            report.persist(approval, candidate, result)
    return result


def _validate(args: argparse.Namespace) -> int:
    result = _validation(args)
    print(json.dumps(result, indent=2))
    status = "EXCEPTED" if ("exception" in result or "generation_report" in result) else "FAIL"
    for gate in result["violations"]:
        print(f"{status} {gate}", file=sys.stderr)
    for violation in result.get("qualification_violations", ()):
        print(f"QUALIFICATION {violation}", file=sys.stderr)
    return int(bool(result["violations"]) and "exception" not in result and "generation_report" not in result)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="forge")
    verbs = parser.add_subparsers(dest="verb", required=True)
    generate = verbs.add_parser("generate", help="generate PNG inputs in scratch")
    generate.add_argument("--repo-root", type=Path)
    generate.add_argument("--pack-root", type=Path)
    generate.add_argument("--authoring-root", type=Path)
    generate.add_argument("--output-dir", type=Path, required=True)
    generate.add_argument("--material", action="append", default=[])
    generate.add_argument("--background", action="append", default=[],
                          help="generate only this background colour texture")
    generate.add_argument("--model-dir", type=Path, action="append", default=[])
    generate.add_argument("--cache-dir", type=Path)
    generate.add_argument("--seed", type=int, default=11)
    generate.add_argument("--model-profile", choices=sorted(MODEL_PROFILES), default=DEFAULT_PROFILE)
    generate.add_argument("--save-raw", type=Path, help="write raw inputs and a replayable diffusion preview")
    generate.add_argument("--background-feather", action="store_true",
                          help="pilot control: restore the 24 px background edge feather")
    modes = generate.add_mutually_exclusive_group()
    modes.add_argument("--mode", choices=[mode.value for mode in GenerationMode], default="diffusion")
    modes.add_argument("--no-gpu", action="store_const", dest="mode", const="cached", help="select cached preview mode")
    pack = verbs.add_parser("pack", help="pack the generated terrain planes in scratch")
    pack.add_argument("--repo-root", type=Path)
    pack.add_argument("--pack-root", type=Path)
    pack.add_argument("--authoring-root", type=Path)
    pack.add_argument("--generated-dir", type=Path, required=True)
    pack.add_argument("--output-dir", type=Path, help="defaults to packed/ next to the generated directory")
    pack.add_argument("--stem", action="append")
    pack.add_argument("--mask-stem", action="append", default=[])
    cook_command = verbs.add_parser("cook", help="cook the registered textures to DDS in scratch")
    cook_command.add_argument("--repo-root", type=Path)
    cook_command.add_argument("--pack-root", type=Path)
    cook_command.add_argument("--authoring-root", type=Path)
    cook_command.add_argument("--generated-dir", type=Path, required=True)
    cook_command.add_argument("--packed-dir", type=Path, help="defaults to packed/ next to the generated directory")
    cook_command.add_argument("--output-dir", type=Path, help="defaults to cooked/ next to the generated directory")
    cook_command.add_argument("--encoder", type=Path, help="path to the texture_forge_encode executable")
    cook_command.add_argument("--cache-dir", type=Path, help="opt in to reusing verified DDS files in a separate cache")
    cook_command.add_argument("--material", action="append", default=[], help="cook only this material's textures")
    cook_command.add_argument("--background", action="append", default=[],
                              help="cook only this background colour texture")
    publish = verbs.add_parser("publish", help="install a prepared set of pack changes")
    publish.add_argument("--repo-root", type=Path)
    publish.add_argument("--pack-root", type=Path, required=True)
    publish.add_argument("--candidate-dir", type=Path, help="scratch tree of pack-relative replacement files")
    publish.add_argument("--remove", action="append", default=[], help="remove an explicit pack-relative path")
    publish.add_argument("--qa-report", type=Path, required=True, help="passing report for these exact changes")
    publish.add_argument("--exception", type=Path, help="the same hash-scoped exception used to approve the candidate")
    publish.add_argument("--generation-report", type=Path,
                         help="the same signed generation report used to approve the candidate")
    recover = verbs.add_parser("recover", help="recover an interrupted pack publication")
    recover.add_argument("--repo-root", type=Path)
    recover.add_argument("--pack-root", type=Path, required=True)
    recovery = recover.add_mutually_exclusive_group(required=True)
    recovery.add_argument("--resume", action="store_const", dest="action", const=resume)
    recovery.add_argument("--rollback", action="store_const", dest="action", const=rollback)
    validate = verbs.add_parser("validate", help="measure DDS quality against one verified cook run")
    validate.add_argument("--repo-root", type=Path)
    validate.add_argument("--pack-root", type=Path)
    validate.add_argument("--generated-dir", type=Path, required=True)
    validate.add_argument("--packed-dir", type=Path, help="defaults to packed/ next to the generated directory")
    validate.add_argument("--cooked-dir", type=Path, help="defaults to cooked/ next to the generated directory")
    validate.add_argument("--material", action="append", default=[], help="measure only this material's textures")
    validate.add_argument("--background", action="append", default=[],
                          help="measure only this background colour texture")
    validate.add_argument("--measure", type=Path, help="path to texture_forge_mips_tests")
    validate.add_argument("--published", action="store_true", help="measure installed DDS against the cook receipt")
    validate.add_argument("--reuse-qa", type=Path, help="reuse exact matching measurements with --published")
    validate.add_argument("--candidate-dir", type=Path, help="scratch tree of pack-relative replacements to approve")
    validate.add_argument("--remove", action="append", default=[], help="approve removal of a pack-relative path")
    validate.add_argument("--qa-report", type=Path, help="approval path; defaults to qa.json in the cook directory")
    validate.add_argument("--exception", type=Path, help="hash-scoped exception for candidate approval")
    validate.add_argument("--generation-report", type=Path,
                          help="signed generation report for candidate approval")
    validate.add_argument("--qualification", action="store_true", help="report trial limits without changing exit status")
    compare = verbs.add_parser("compare", help="run the same assets under several diffusion schedules")
    compare.add_argument("--repo-root", type=Path, help="checkout root; discovered by default")
    compare.add_argument("--out", type=Path, required=True, help="review directory, absent or empty")
    compare.add_argument("--asset", action="append", required=True, help="material ident, repeatable")
    compare.add_argument("--variant", action="append", default=[],
                         help="variant label (repeatable); defaults to turbo-3step, turbo-4step, base-24step")
    compare.add_argument("--seed", type=int, default=11)
    compare.add_argument("--mode", choices=["diffusion", "procedural"], default="diffusion")
    compare.add_argument("--pack-root", type=Path)
    compare.add_argument("--play-scale", action="store_true", help="review adjacent cooked materials at 18 and 37 px")
    compare.add_argument("--cooked-dir", type=Path, help="DDS cook to review; defaults to the installed pack")
    compare.add_argument("--blind", action="store_true", help="label play-scale swatches by number")
    compare.add_argument("--download", action="store_true",
                         help="fetch any missing pinned snapshot for the selected profiles")
    all_command = verbs.add_parser("all", help="generate, pack, cook and validate one scratch run")
    all_command.add_argument("--repo-root", type=Path, help="checkout root; discovered by default")
    all_command.add_argument("--out", type=Path, required=True,
                             help="run root; writes generated/, packed/ and cooked/ below it")
    all_command.add_argument("--material", action="append", default=[])
    all_command.add_argument("--background", action="append", default=[],
                             help="run only this background colour texture")
    all_command.add_argument("--mask-stem", action="append", default=[],
                             help="enable an additional authored surface emission mask")
    all_command.add_argument("--seed", type=int, default=11)
    all_command.add_argument("--mode", choices=[mode.value for mode in GenerationMode], default="diffusion")
    all_command.add_argument("--download", action="store_true",
                             help="fetch the pinned SDXL-Turbo snapshot when the model directory is empty")
    all_command.add_argument("--encoder", type=Path)
    all_command.add_argument("--measure", type=Path)
    all_command.add_argument("--model-dir", type=Path)
    all_command.add_argument("--pack-root", type=Path)
    all_command.add_argument("--cache-dir", type=Path)
    all_command.add_argument("--model-profile", choices=sorted(MODEL_PROFILES), default=DEFAULT_PROFILE)
    all_command.add_argument("--save-raw", type=Path, help="write raw inputs and a replayable diffusion preview")
    all_command.add_argument("--background-feather", action="store_true",
                             help="pilot control: restore the 24 px background edge feather")

    arguments = list(sys.argv[1:] if argv is None else argv)
    try:
        args = parser.parse_args(arguments)
    except SystemExit as status:
        return status.code

    try:
        if getattr(args, "background", None) and getattr(args, "material", None):
            raise ValueError("--material and --background are mutually exclusive")
        if args.verb == "all":
            return _all(args, arguments)
        if args.verb == "compare":
            return _compare(args, arguments)
        if args.verb == "pack":
            _pack(args)
            return 0
        if args.verb == "cook":
            _cook(args)
            return 0
        if args.verb == "publish":
            _publish(args)
            return 0
        if args.verb == "recover":
            args.action(resolve(repo_root=args.repo_root, pack_root=args.pack_root).pack_root)
            return 0
        if args.verb == "validate":
            return _validate(args)
        if len(args.model_dir) > 1:
            raise ValueError("--model-dir may be given only once")
        paths = resolve(repo_root=args.repo_root, pack_root=args.pack_root, authoring_root=args.authoring_root,
                        output_root=args.output_dir)
        tools = paths.repo_root / "tools/texture-forge"
        model = args.model_dir[0] if args.model_dir else tools / ".models/sdxl-turbo"
        cache = args.cache_dir if args.cache_dir is not None else tools / "output/cache"
        if GenerationMode(args.mode) is GenerationMode.cached and args.model_profile != DEFAULT_PROFILE:
            raise ValueError("--model-profile needs --mode diffusion or procedural; cached anchors are turbo-only")
        generate_run(
            paths, Catalogue.load(paths), requested=args.material, mode=GenerationMode(args.mode), seed=args.seed,
            model_dir=(paths.repo_root / model).resolve(), cache_root=(paths.repo_root / cache).resolve(),
            background_feather=args.background_feather, model_profile=args.model_profile,
            save_raw=_absolute(paths.repo_root, args.save_raw) if args.save_raw is not None else None,
            backgrounds=args.background,
        )
    except (OSError, ValueError, KeyError, RuntimeError, ImportError) as error:
        print(f"forge {args.verb}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
