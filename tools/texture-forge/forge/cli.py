"""Command-line entry point for the PPR texture forge."""

import argparse
import sys
from pathlib import Path

from .catalogue import Catalogue
from .diffusion import GenerationMode
from .paths import resolve
from .run import generate_run

_PENDING = {"cook": 8, "pack": 6, "publish": 9, "validate": 11, "recover": 9}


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
    for verb in _PENDING:
        verbs.add_parser(verb)

    try:
        args, extra = parser.parse_known_args(argv)
        if args.verb == "generate" and extra:
            parser.error(f"unrecognized arguments: {' '.join(extra)}")
    except SystemExit as status:
        return status.code
    if args.verb in _PENDING:
        print(f"forge {args.verb}: not implemented until Task {_PENDING[args.verb]}", file=sys.stderr)
        return 1

    try:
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
        print(f"forge generate: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
