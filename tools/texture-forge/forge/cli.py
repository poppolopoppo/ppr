"""Command-line entry point for the PPR texture forge."""

import argparse
import hashlib
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from .catalogue import Catalogue
from .cook.arh import build
from .cook.encode import cook
from .diffusion import GenerationMode
from .paths import resolve
from .publish.receipt import require_no_pending
from .publish.recover import resume, rollback
from .publish.stage import commit, stage
from .qa import gates, qualification, report
from .run import _scratch_destination, generate_run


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
    cook(generated, packed, output, Catalogue.load(paths), executable=executable, cache_dir=cache)


def _publish(args: argparse.Namespace) -> None:
    paths = resolve(repo_root=args.repo_root, pack_root=args.pack_root)
    pack_root = paths.pack_root
    require_no_pending(pack_root)

    changes = {}
    if args.candidate_dir is not None:
        source = (paths.repo_root / args.candidate_dir).resolve()
        if (not source.is_relative_to(paths.repo_root) or not source.is_dir()
                or source.is_relative_to(pack_root) or pack_root.is_relative_to(source)):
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
    if not changes:
        raise ValueError("publish requires candidate files or explicit --remove paths")
    for relative in changes:
        if relative != "pack.toml" and (
            not relative.startswith("textures/") or Path(relative).suffix not in (".dds", ".png", ".toml")
        ):
            raise ValueError(f"{relative}: expected a pack texture, descriptor, or pack.toml")

    commit(pack_root, stage(pack_root, changes))


def _validate(args: argparse.Namespace) -> int:
    base = resolve(repo_root=args.repo_root, pack_root=args.pack_root)
    root = base.repo_root
    generated = (root / args.generated_dir).resolve()
    packed = (root / args.packed_dir).resolve() if args.packed_dir is not None else generated.with_name("packed")
    if not all(path.is_relative_to(root) for path in (generated, packed)):
        raise ValueError("--generated-dir and --packed-dir must be inside repo_root")
    forge = resolve(repo_root=root, pack_root=base.pack_root,
                    output_root=args.cooked_dir if args.cooked_dir is not None else generated.with_name("cooked"))
    measurement = (root / args.measure).resolve() if args.measure is not None else None
    paths = report.ValidationPaths(forge, generated, packed, measurement, args.published)
    result = report.render(paths, materials=args.material)
    result["violations"] = gates.check(result, thresholds=gates.THRESHOLDS)
    if args.qualification:
        result["qualification_violations"] = qualification.check_qualification(result)
    print(json.dumps(result, indent=2))
    for gate in result["violations"]:
        print(f"FAIL {gate}", file=sys.stderr)
    for violation in result.get("qualification_violations", ()):
        print(f"QUALIFICATION {violation}", file=sys.stderr)
    return int(bool(result["violations"]))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="forge")
    verbs = parser.add_subparsers(dest="verb", required=True)
    generate = verbs.add_parser("generate", help="generate PNG inputs in scratch")
    generate.add_argument("--repo-root", type=Path)
    generate.add_argument("--pack-root", type=Path)
    generate.add_argument("--authoring-root", type=Path)
    generate.add_argument("--output-dir", type=Path, required=True)
    generate.add_argument("--material", action="append", default=[])
    generate.add_argument("--model-dir", type=Path, action="append", default=[])
    generate.add_argument("--cache-dir", type=Path)
    generate.add_argument("--seed", type=int, default=11)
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
    publish = verbs.add_parser("publish", help="install a prepared set of pack changes")
    publish.add_argument("--repo-root", type=Path)
    publish.add_argument("--pack-root", type=Path, required=True)
    publish.add_argument("--candidate-dir", type=Path, help="scratch tree of pack-relative replacement files")
    publish.add_argument("--remove", action="append", default=[], help="remove an explicit pack-relative path")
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
    validate.add_argument("--measure", type=Path, help="path to texture_forge_mips_tests")
    validate.add_argument("--published", action="store_true", help="measure installed DDS against the cook receipt")
    validate.add_argument("--qualification", action="store_true", help="report trial limits without changing exit status")

    try:
        args = parser.parse_args(argv)
    except SystemExit as status:
        return status.code

    try:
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
        generate_run(
            paths, Catalogue.load(paths), requested=args.material, mode=GenerationMode(args.mode), seed=args.seed,
            model_dir=(paths.repo_root / model).resolve(), cache_root=(paths.repo_root / cache).resolve(),
            background_feather=args.background_feather,
        )
    except (OSError, ValueError, KeyError, RuntimeError, ImportError) as error:
        print(f"forge {args.verb}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
