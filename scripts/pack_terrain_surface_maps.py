#!/usr/bin/env python3
"""Bake authored terrain AO/roughness/height planes and update a worldgen pack.

Requires Python 3.11+ and Pillow. Rerunning the command with the same inputs
recreates the same pixels, descriptors and manifest without duplicating entries.
"""

from __future__ import annotations

import argparse
from io import BytesIO
from pathlib import Path
import re
import sys
import tomllib

from PIL import Image


CHANNELS = ("ao", "roughness", "height")
ALBEDO_PATH = re.compile(r"textures/([a-z0-9_]+)\.png")
MAX_MANIFEST_BYTES = 72 * 1024
MAX_ASSETS = 4096
OPAQUE_HEIGHT_SCALE = "0.05"
LEGACY_HEIGHT = re.compile(rb"(?m)^([ \t]*height_scale_m[ \t]*=[ \t]*)0\.01(?=[ \t]*(?:#|\r?$))")


def read_plane(path: Path, size: tuple[int, int]) -> Image.Image:
    with Image.open(path) as source:
        if source.format != "PNG" or source.mode not in ("L", "LA", "RGB", "RGBA") or source.n_frames != 1:
            raise ValueError(f"{path}: expected a single 8-bit grayscale or RGB(A) PNG")
        if source.size != size:
            raise ValueError(f"{path}: dimensions {source.size} differ from albedo {size}")
        if source.mode in ("L", "LA"):
            return source.getchannel("L")

        red, green, blue = (source.getchannel(channel) for channel in "RGB")
        if red.tobytes() != green.tobytes() or red.tobytes() != blue.tobytes():
            raise ValueError(f"{path}: expected grayscale RGB channels")
        return red


def bake_image(albedo: Path, sides: list[Path]) -> bytes:
    with Image.open(albedo) as source:
        if source.format != "PNG":
            raise ValueError(f"{albedo}: expected PNG albedo")
        size = source.size

    planes = [read_plane(side, size) for side in sides]
    packed = Image.merge("RGBA", (*planes, Image.new("L", size, 255)))
    output = BytesIO()
    packed.save(output, format="PNG", compress_level=9)
    return output.getvalue()


def pack_outputs(root: Path, *, height_only: bool) -> tuple[dict[Path, bytes], int, int]:
    manifest_path = root / "pack.toml"
    manifest = manifest_path.read_bytes()
    pack = tomllib.loads(manifest.decode("utf-8"))
    assets = pack["assets"]
    outputs: dict[Path, bytes] = {}
    registrations: list[str] = []
    stems: set[str] = set()
    migrated = 0

    for entry in assets.values():
        if entry["kind"] != "sim.material":
            continue
        material = root / entry["descriptor"]
        text = material.read_bytes()
        row = tomllib.loads(text.decode("utf-8"))
        appearance = row.get("appearance", {})
        if row.get("representation") != "terrain" or "albedo_texture" not in appearance:
            continue

        reference = appearance["albedo_texture"]
        owner, separator, name = reference.rpartition(":")
        if separator and owner != pack["pack_id"]:
            continue
        albedo = assets.get(name)
        if not albedo or albedo["kind"] != "image.texture":
            raise ValueError(f"{material}: unresolved local albedo reference {reference}")
        descriptor = tomllib.loads((root / albedo["descriptor"]).read_text(encoding="utf-8"))
        source = ALBEDO_PATH.fullmatch(descriptor["source"])
        if source is None:
            continue

        stem = source[1]
        ident = f"arh_{stem}"
        sides = [root / "textures" / f"{stem}_{channel}.png" for channel in CHANNELS]
        present = [side.is_file() for side in sides]
        if not any(present) and ident not in assets and appearance.get("surface_texture") != ident:
            continue
        if not all(present):
            raise ValueError(f"{next(side for side, exists in zip(sides, present) if not exists)}: missing source plane")
        if "texture_period_m" not in appearance:
            raise ValueError(f"{material}: matching terrain must have a texture period")

        alpha_mode = appearance.get("alpha_mode", "opaque")
        if alpha_mode not in ("opaque", "blend"):
            raise ValueError(f"{material}: unknown alpha mode {alpha_mode}")
        scale = "0.0" if alpha_mode == "blend" else OPAQUE_HEIGHT_SCALE
        present_fields = ("surface_texture" in appearance, "height_scale_m" in appearance)
        if any(present_fields):
            current_scale = appearance.get("height_scale_m")
            if appearance.get("surface_texture") != ident:
                raise ValueError(f"{material}: conflicting authored surface texture or height")
            if alpha_mode == "opaque" and current_scale == 0.01 and ident in assets:
                updated, count = LEGACY_HEIGHT.subn(rb"\g<1>" + OPAQUE_HEIGHT_SCALE.encode(), text)
                if count != 1:
                    raise ValueError(f"{material}: expected a single canonical legacy height assignment")
                outputs[material] = updated
            elif current_scale != float(scale):
                raise ValueError(f"{material}: conflicting authored surface texture or height")
        elif height_only:
            raise ValueError(f"{material}: height-only migration requires an existing ARH mapping")
        else:
            newline = b"\r\n" if b"\r\n" in text else b"\n"
            anchor = b"[appearance]" + newline
            if text.count(anchor) != 1:
                raise ValueError(f"{material}: expected a single [appearance] header")
            fields = [f'surface_texture = "{ident}"'.encode(), f"height_scale_m = {scale}".encode()]
            outputs[material] = text.replace(anchor, anchor + newline.join(fields) + newline, 1)
        migrated += 1

        if stem in stems:
            continue
        stems.add(stem)
        asset = f"textures/{ident}.toml"
        registration = {"kind": "image.texture", "descriptor": asset}
        packed = root / "textures" / f"{ident}.png"
        if height_only:
            if assets.get(ident) != registration or not (root / asset).is_file() or not packed.is_file():
                raise ValueError(f"{manifest_path}: missing or conflicting existing ARH registration for {ident}")
            continue
        if ident not in assets:
            registrations.append(f'[assets.{ident}]\nkind = "image.texture"\ndescriptor = "{asset}"\n')
        elif assets[ident] != registration:
            raise ValueError(f"{manifest_path}: conflicting registration for {ident}")
        outputs[root / asset] = (
            f'schema_version = 1\nsource = "textures/{ident}.png"\ninterpretation = "data"\n'
            'mip_policy = "mitchell"\nfull_chain = true\nhigh_quality = false\npreserve_coverage = false\n'
            "alpha_cutoff = 0.5\n"
        ).encode()
        outputs[packed] = bake_image(root / source[0], sides)

    if registrations:
        manifest = manifest.rstrip(b"\r\n") + b"\n\n" + "\n".join(sorted(registrations)).encode()
    if len(manifest) > MAX_MANIFEST_BYTES or len(assets) + len(registrations) > MAX_ASSETS:
        raise ValueError(f"{manifest_path}: manifest exceeds the pack admission limit")
    outputs[manifest_path] = manifest
    return outputs, migrated, len(stems)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--height-only", action="store_true", help="update existing material scales without baking PNGs")
    parser.add_argument("packs", nargs="+", type=Path, help="worldgen pack directories containing pack.toml")
    args = parser.parse_args()

    try:
        # Finish all validation and encoding before modifying any of the packs.
        plans = [(root, *pack_outputs(root, height_only=args.height_only)) for root in args.packs]
        for root, outputs, rows, stems in plans:
            for path, content in outputs.items():
                if not path.is_file() or path.read_bytes() != content:
                    path.write_bytes(content)
            encoded = sum(len(content) for path, content in outputs.items() if path.suffix == ".png")
            images = "PNG bake skipped" if args.height_only else f"{encoded} PNG bytes"
            changed = sum(path.parent == root / "materials" for path in outputs)
            print(f"{root}: {rows} material rows ({changed} updated), {stems} ARH textures, {images}, "
                  f"{len(outputs[root / 'pack.toml'])} manifest bytes")
    except (OSError, KeyError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
