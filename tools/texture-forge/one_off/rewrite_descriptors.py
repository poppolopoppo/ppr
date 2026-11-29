"""One-time scratch pack converter for the DDS cutover. Remove in Task 23.

Run with --output-dir pointing at a new scratch directory. --pack-root
defaults to the pre-cutover worldgen pack. The copy retains the old payloads
and nonregistered descriptors; only registered texture descriptors change.
"""

import argparse
import json
import shutil
import tomllib
from pathlib import Path, PurePosixPath
from tempfile import TemporaryDirectory

WORLDGEN = Path(__file__).resolve().parents[3] / "assets/worldgen"
ROLES = {"color": "colour", "normal": "normal", "data": "surface"}


def relative_path(value: str) -> PurePosixPath:
    path = PurePosixPath(value)
    if (not path.parts or path.is_absolute() or ".." in path.parts or "\\" in value
            or ":" in value or path.as_posix() != value):
        raise ValueError(f"expected a canonical pack-relative path: {value!r}")
    return path


def rewrite(pack: Path, output: Path) -> int:
    if output.exists() or output.is_symlink():
        raise ValueError("--output-dir must be a new scratch directory")
    pack = pack.resolve(strict=True)
    output = output.resolve()
    if any(output.is_relative_to(root) or root.is_relative_to(output) for root in (WORLDGEN.resolve(), pack)):
        raise ValueError("--output-dir must be outside assets/worldgen and separate from --pack-root")
    for path in pack.rglob("*"):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError(f"{path}: expected a regular pack entry")

    manifest = (pack / "pack.toml").read_bytes()
    parsed = tomllib.loads(manifest.decode("utf-8"))
    if parsed.get("schema_version") != 1:
        raise ValueError("expected a schema-1 pack.toml")
    descriptors = [relative_path(row["descriptor"]) for row in parsed["assets"].values()
                   if row["kind"] == "image.texture"]
    if len(descriptors) != 196 or len({path.as_posix().casefold() for path in descriptors}) != 196:
        raise ValueError("expected 196 separately registered texture descriptors")

    replacements = {}
    for path in descriptors:
        if path.suffix != ".toml" or path.as_posix().casefold() == "pack.toml":
            raise ValueError(f"{path}: expected a texture descriptor")
        with (pack / path).open("rb") as stream:
            legacy = tomllib.load(stream)
        source = relative_path(legacy["source"])
        role = ROLES.get(legacy.get("interpretation"))
        if legacy.get("schema_version") != 1 or source.suffix != ".png" or role is None:
            raise ValueError(f"{path}: expected a pre-cutover schema-1 PNG texture descriptor")
        dds_source = json.dumps(source.with_suffix(".dds").as_posix(), ensure_ascii=False)
        replacements[path] = f'schema_version = 1\nsource = {dds_source}\nrole = "{role}"\n'

    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".rewrite-descriptors-", dir=output.parent) as temporary:
        candidate = Path(temporary) / "pack"
        shutil.copytree(pack, candidate)
        if (candidate / "pack.toml").read_bytes() != manifest:
            raise ValueError("pack.toml changed during the scratch copy")
        for path, content in replacements.items():
            (candidate / path).write_bytes(content.encode("utf-8"))
        if output.exists() or output.is_symlink():
            raise ValueError("--output-dir appeared during the scratch copy")
        candidate.rename(output)
    return len(replacements)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack-root", type=Path, default=WORLDGEN / "default")
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    try:
        count = rewrite(args.pack_root, args.output_dir)
    except (OSError, ValueError, KeyError) as error:
        parser.error(str(error))
    print(f"Rewrote {count} registered texture descriptors in {args.output_dir}")


if __name__ == "__main__":
    main()
