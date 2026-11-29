"""Command-line entry point for the PPR texture forge."""

import argparse
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from .catalogue import Catalogue
from .cook.arh import build
from .diffusion import GenerationMode
from .paths import resolve
from .publish.receipt import require_no_pending
from .publish.recover import resume, rollback
from .publish.stage import commit, stage
from .run import _scratch_destination, generate_run

_PENDING = {"cook": 8, "validate": 11}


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

    candidates = build(generated, Catalogue.load(paths), stems=args.stem, mask_stems=args.mask_stem)
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-pack-", dir=output.parent) as temporary:
        packed = Path(temporary) / "packed"
        textures = packed / "textures"
        textures.mkdir(parents=True)
        for candidate in candidates:
            (textures / f"{candidate.ident}.png").write_bytes(candidate.png)

        if output.exists():
            output.rmdir()
        packed.rename(output)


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
    for verb in _PENDING:
        verbs.add_parser(verb)

    try:
        args, extra = parser.parse_known_args(argv)
        if args.verb not in _PENDING and extra:
            parser.error(f"unrecognized arguments: {' '.join(extra)}")
    except SystemExit as status:
        return status.code
    if args.verb in _PENDING:
        print(f"forge {args.verb}: not implemented until Task {_PENDING[args.verb]}", file=sys.stderr)
        return 1

    try:
        if args.verb == "pack":
            _pack(args)
            return 0
        if args.verb == "publish":
            _publish(args)
            return 0
        if args.verb == "recover":
            args.action(resolve(repo_root=args.repo_root, pack_root=args.pack_root).pack_root)
            return 0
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
        )
    except (OSError, ValueError, KeyError, RuntimeError, ImportError) as error:
        print(f"forge {args.verb}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
