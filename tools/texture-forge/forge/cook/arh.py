"""Pack the generated AO, roughness, height, and emissive planes."""

import re
from collections.abc import Iterable
from dataclasses import dataclass
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageChops, PngImagePlugin

from ..catalogue import Catalogue
from ..generated import read_file, read_record

ARH_PLANES = ("ao", "roughness", "height", "emissive")
AUTHORED_EMISSION_MASKS = frozenset({"crystal"})


class ArhPackError(ValueError):
    """A run cannot supply an unambiguous ARH candidate."""


@dataclass(frozen=True)
class ArhCandidate:
    stem: str
    ident: str
    png: bytes
    descriptor: bytes


def _descriptor(catalogue: Catalogue, stem: str) -> bytes:
    ident = f"arh_{stem}"
    binding = catalogue.textures.get(ident)
    if (re.fullmatch(r"[a-z0-9_]+", stem) is None or binding is None
            or binding.role != "surface" or binding.source_basename != f"{ident}.dds"):
        raise ArhPackError(f"{stem}: no registered surface binding for {ident}")
    return f'schema_version = 1\nsource = "{binding.source_relative.as_posix()}"\nrole = "surface"\n'.encode()


def _open_png(content: bytes, location: str) -> Image.Image:
    try:
        image = Image.open(BytesIO(content))
        with image:
            if image.format != "PNG" or image.n_frames != 1 or content[24] != 8:
                raise ArhPackError(f"{location}: expected a single 8-bit PNG")
            return image.copy()
    except (OSError, Image.DecompressionBombError) as error:
        raise ArhPackError(f"{location}: cannot decode PNG: {error}") from error


def _scalar(image: Image.Image, location: str) -> Image.Image:
    if image.mode in ("L", "LA"):
        return image.getchannel("L")
    if image.mode in ("RGB", "RGBA"):
        red, green, blue = (image.getchannel(channel) for channel in "RGB")
        if red.tobytes() == green.tobytes() == blue.tobytes():
            return red
    raise ArhPackError(f"{location}: expected a grayscale scalar plane")


def build(
    generated_dir: Path, catalogue: Catalogue, *, stems: Iterable[str] | None = None,
    mask_stems: Iterable[str] = (), legacy_masks: bool = True,
) -> list[ArhCandidate]:
    """Return one candidate per selected registration, with no filesystem writes."""
    selected = set(stems) if stems is not None else {
        key.removeprefix("arh_") for key, binding in catalogue.textures.items()
        if key.startswith("arh_") and binding.role == "surface"
    }
    masked = set(mask_stems)
    if masked - selected:
        raise ArhPackError(f"mask stems not selected for packing: {', '.join(sorted(masked - selected))}")
    if legacy_masks:
        masked.update(AUTHORED_EMISSION_MASKS & selected)

    root = Path(generated_dir).resolve()
    try:
        record = read_record(root, catalogue.pack_id)
        candidates = []
        for stem in sorted(selected):
            descriptor = _descriptor(catalogue, stem)
            channels = []
            extent = None
            for plane in ARH_PLANES:
                relative = f"planes/{stem}/{plane}.png"
                image = _open_png(read_file(root, record, relative), relative)
                if extent is None:
                    extent = image.size
                if image.size != extent:
                    raise ArhPackError(f"{relative}: dimensions {image.size} differ from AO {extent}")
                if plane != "emissive":
                    scalar = _scalar(image, relative)
                    if stem == "water" and plane == "roughness" and scalar.getextrema()[1] <= 255 // 4:
                        # Use the available green range without changing the
                        # roughness ratio sampled against the mip tail.
                        scalar = scalar.point(lambda value: value * 4)
                    channels.append(scalar)
                    continue

                if image.mode not in ("RGB", "RGBA"):
                    raise ArhPackError(f"{relative}: expected an RGB emissive plane")
                if stem in masked:
                    red, green, blue = (image.getchannel(channel) for channel in "RGB")
                    channels.append(ImageChops.lighter(ImageChops.lighter(red, green), blue))
                else:
                    channels.append(Image.new("L", extent, 255))

            png = BytesIO()
            metadata = PngImagePlugin.PngInfo()
            metadata.add(b"gAMA", (100_000).to_bytes(4, "big"))
            Image.merge("RGBA", channels).save(png, format="PNG", pnginfo=metadata)
            candidates.append(ArhCandidate(stem, f"arh_{stem}", png.getvalue(), descriptor))
        validate(candidates, catalogue)
        return candidates
    except ArhPackError:
        raise
    except (OSError, ValueError) as error:
        raise ArhPackError(str(error)) from error


def validate(candidates: Iterable[ArhCandidate], catalogue: Catalogue) -> None:
    seen = set()
    for candidate in candidates:
        if candidate.ident in seen:
            raise ArhPackError(f"{candidate.stem}: duplicate candidate {candidate.ident}")
        if (candidate.ident != f"arh_{candidate.stem}"
                or candidate.descriptor != _descriptor(catalogue, candidate.stem)):
            raise ArhPackError(f"{candidate.stem}: candidate does not match its surface registration")
        seen.add(candidate.ident)

        image = _open_png(candidate.png, candidate.stem)
        if image.mode != "RGBA" or "srgb" in image.info or image.info.get("gamma", 1.0) != 1.0:
            raise ArhPackError(f"{candidate.stem}: expected a linear RGBA PNG")
        if image.getchannel("A").getextrema()[1] == 0:
            raise ArhPackError(f"{candidate.stem}: emissive mask is entirely black")
