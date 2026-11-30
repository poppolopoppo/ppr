"""Run one asset set under several diffusion schedules and write review sheets."""

import hashlib
import json
import re
from dataclasses import asdict, dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from pprlib.quality import load_spec

from .anchors import NEW_FAMILIES, anchor_strength
from .catalogue import Catalogue, _read_toml
from .channels import render
from .diffusion import GenerationContext, GenerationMode
from .diffusion.models import MODEL_PROFILES, profile_of
from .diffusion.modes import anchor_plan
from .diffusion.replay import RunSampler, environment, recipe_hash
from .generation import authored_surface_base, prepare_terrain
from .paths import ForgePaths
from .run import _depth, _scratch_destination, _special_texture, _write_png, recipe_owners
from .structure import AUTHORED_SURFACES, FAMILY_OF

TILE_SCALE = 2
TILE_COPIES = 3
CELL = 384
LABEL_WIDTH = 240
GAP = 8
BACKGROUND_PREFIX = "background_"


@dataclass(frozen=True)
class Variant:
    """One sampling schedule under one model profile."""

    label: str
    profile: str
    steps: int
    guidance: float
    strength: float | None = None


DEFAULT_VARIANTS = (
    Variant("turbo-3step", "turbo", 3, 0.7),
    Variant("turbo-4step", "turbo", 4, 1.0),
    Variant("base-24step", "sdxl-base", 24, 4.0),
)


def variant_table() -> dict[str, Variant]:
    return {variant.label: variant for variant in DEFAULT_VARIANTS}


def resolve_variants(labels) -> list[Variant]:
    """The requested variants in order, or the three defaults."""
    if not labels:
        return list(DEFAULT_VARIANTS)
    known = variant_table()
    selected = []
    for label in labels:
        if label not in known:
            raise ValueError(f"unknown variant {label!r}; expected one of {', '.join(sorted(known))}")
        if known[label] not in selected:
            selected.append(known[label])
    return selected


def _strength(variant: Variant, family: str) -> float:
    if variant.strength is not None:
        return variant.strength
    return anchor_strength(MODEL_PROFILES[variant.profile], family)


def _font(size: int):
    try:
        return ImageFont.truetype("DejaVuSans.ttf", size)
    except OSError:
        try:
            return ImageFont.load_default(size=size)
        except TypeError:  # Pillow without sized default fonts
            return ImageFont.load_default()


def _tile(pixels: np.ndarray) -> Image.Image:
    image = Image.fromarray(pixels)
    scaled = image.resize((image.width * TILE_SCALE, image.height * TILE_SCALE),
                         Image.Resampling.NEAREST)
    tiled = Image.new(image.mode, (scaled.width * TILE_COPIES, scaled.height * TILE_COPIES))
    for row in range(TILE_COPIES):
        for column in range(TILE_COPIES):
            tiled.paste(scaled, (column * scaled.width, row * scaled.height))
    return tiled


def _sheet(asset: str, rows: list[tuple[Variant, Image.Image, Image.Image, Image.Image]]) -> Image.Image:
    header = 34
    sheet = Image.new("RGB", (LABEL_WIDTH + 3 * CELL, header + len(rows) * (CELL + GAP)), (24, 24, 28))
    draw = ImageDraw.Draw(sheet)
    font = _font(18)
    small = _font(15)
    for index, title in enumerate(("raw input", "finished", "3x3 tile")):
        draw.text((LABEL_WIDTH + index * CELL + 10, 8), title, fill=(230, 230, 230), font=font)

    for row_index, (variant, raw, finished, tile) in enumerate(rows):
        top = header + row_index * (CELL + GAP)
        draw.text((12, top + 12), variant.label, fill=(255, 255, 255), font=font)
        draw.text((12, top + 40), f"steps {variant.steps}", fill=(200, 200, 200), font=small)
        draw.text((12, top + 62), f"guidance {variant.guidance:g}", fill=(200, 200, 200), font=small)
        draw.text((12, top + 84), f"profile {variant.profile}", fill=(200, 200, 200), font=small)
        for column, cell in enumerate((raw, finished, tile)):
            resized = cell.resize((CELL, CELL), Image.Resampling.LANCZOS)
            position = (LABEL_WIDTH + column * CELL, top)
            if resized.mode == "RGBA":
                sheet.paste(resized, position, resized)
            else:
                sheet.paste(resized, position)
    return sheet


def _background_binding(catalogue: Catalogue, stem: str):
    for binding in catalogue.textures.values():
        if binding.role == "colour" and Path(binding.source_basename).stem == stem:
            return binding
    return None


def resolve_assets(catalogue: Catalogue, assets: list[str]) -> list[tuple[str, str, object]]:
    """[(asset, kind, payload)] for material ids or background colour stems."""
    stems = catalogue.colour_stems()
    resolved = []
    for asset in assets:
        if asset.startswith(BACKGROUND_PREFIX):
            binding = _background_binding(catalogue, asset)
            if binding is None:
                raise ValueError(f"{asset}: no registered colour background texture")
            resolved.append((asset, "background", binding))
            continue
        if asset not in catalogue.materials:
            raise ValueError(f"{asset}: unknown material or background asset")
        if asset not in stems:
            raise ValueError(f"{asset}: material has no local colour texture to generate")
        resolved.append((asset, "material", catalogue.material(asset)))
    return resolved


def sampling_required(catalogue: Catalogue, assets: list[str]) -> bool:
    stems = catalogue.colour_stems()
    return any(kind == "background" or stems[asset] not in AUTHORED_SURFACES
               for asset, kind, _ in resolve_assets(catalogue, assets))


def run_compare(paths: ForgePaths, catalogue: Catalogue, *, assets: list[str], variants: list[Variant],
                mode: GenerationMode, seed: int, model_dirs: dict[str, Path]) -> int:
    """Write raw/finished/tile evidence and one labelled sheet per asset."""
    _scratch_destination(paths)
    out = paths.output_root
    stems = catalogue.colour_stems()
    owners = recipe_owners(catalogue)
    resolved = resolve_assets(catalogue, assets)
    anchor_indices = anchor_plan(stems[asset] for asset, kind, _ in resolved if kind == "material")
    structure = paths.authoring_root / "structure"
    calibration_path = structure / "calibration.toml"
    calibration = _read_toml(calibration_path) if calibration_path.is_file() else {}
    reference = None
    backends = {}
    if model_dirs:
        from .diffusion.models import load_model
        from .diffusion.sampler import Sampler

        reference = load_spec(str(paths.repo_root / "tools/texture-forge/reference_spec.json"))
        for name, directory in model_dirs.items():
            model = load_model(model_dir=directory, profile=name)
            backends[name] = Sampler(model), model.record()

    recipe = recipe_hash(paths)
    execution = environment(gpu=bool(backends))
    variant_records = {}

    for name in ("raw", "finished", "tiles", "compare"):
        (out / name).mkdir(parents=True, exist_ok=True)

    sheets: dict[str, list] = {asset: [] for asset, _, _ in resolved}
    with TemporaryDirectory(prefix=".forge-compare-", dir=out) as temporary:
        scratch = Path(temporary)
        for variant in variants:
            profile = profile_of(variant.profile)
            sampler = None
            model_record = profile.record() | {"used": False}
            if variant.profile in backends:
                backend, model_record = backends[variant.profile]
                sampler = RunSampler(backend, seed=seed, recipe=recipe, model=model_record,
                                     environment=execution)
            variant_records[variant.label] = {"schedule": asdict(variant), "model": model_record,
                                              "samples": sampler.calls if sampler else []}
            anchors = {}
            for asset, kind, payload in resolved:
                captured = {}

                def capture(name, anchor, sink=captured):
                    sink["anchor"] = anchor

                if kind == "background":
                    # the production special-texture path: prompt, stencil, calibrated finish
                    finished = _special_texture(
                        payload, structure, mode, seed, calibration, sampler,
                        profile=profile, steps=variant.steps,
                        guidance=variant.guidance, raw_sink=capture)
                else:
                    stem = stems[asset]
                    material = owners[stem]
                    if sampler is not None:
                        sampler.asset = stem
                    ctx = GenerationContext(
                        stem, seed=seed, sampler=sampler, reference=reference,
                        anchors=anchors, anchor_indices=anchor_indices, profile=profile, steps=variant.steps,
                        guidance=variant.guidance, strength=variant.strength)
                    base = authored_surface_base(
                        paths.repo_root, scratch / f"{variant.label}-{stem}", stem, ctx.size) \
                        if stem in AUTHORED_SURFACES else None
                    hex_rgba = material.appearance.get("color_rgba")
                    if not isinstance(hex_rgba, str) or re.fullmatch(r"[0-9a-fA-F]{8}", hex_rgba) is None:
                        raise ValueError(f"{material.path}: expected an eight-digit color_rgba")
                    terrain = prepare_terrain(
                        ctx, mode, target_hex="#" + hex_rgba[:6].upper(),
                        roughness=float(material.appearance.get("roughness", 1.0)),
                        normal_depth=_depth(calibration, stem, mode), authored_base=base,
                        raw_sink=capture)
                    finished = render("albedo", terrain)

                raw = (np.clip(captured["anchor"], 0, 1) * 255).astype(np.uint8)
                tile = _tile(finished)
                _write_png(out / "raw" / f"{asset}__{variant.label}.png", raw, srgb=True)
                _write_png(out / "finished" / f"{asset}__{variant.label}.png", finished, srgb=True)
                tile.save(out / "tiles" / f"{asset}__{variant.label}.png")
                sheets[asset].append((variant, Image.fromarray(raw), Image.fromarray(finished), tile))

    for asset, rows in sheets.items():
        _sheet(asset, rows).save(out / "compare" / f"{asset}.png")
    (out / "README.md").write_text(_readme_text(resolved, variants, stems, mode, seed), encoding="utf-8")
    record = {
        "schema_version": 1, "mode": mode.value, "seed": seed, "recipe_sha256": recipe,
        "environment": execution, "variants": variant_records,
        "recipes": {asset: {"owner": owners[stems[asset]].ident,
                            "descriptor_sha256": hashlib.sha256(owners[stems[asset]].path.read_bytes()).hexdigest()}
                    for asset, kind, _ in resolved if kind == "material"},
        "files": {path.relative_to(out).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in sorted(out.rglob("*.png"))},
    }
    (out / "compare.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    print(f"compare: {len(assets)} assets x {len(variants)} variants -> {out}")
    return 0


def _readme_text(resolved, variants, stems, mode, seed) -> str:
    custom = ", ".join(sorted(NEW_FAMILIES))
    lines = [
        "# Model comparison",
        "",
        f"Mode: `{mode.value}`. Seed: `{seed}`. One directory per evidence kind:",
        "`raw/` is the pre-finish anchor, `finished/` the exported source, `tiles/` a",
        f"{TILE_COPIES}x{TILE_COPIES} repeat at {TILE_SCALE}x nearest without a phase roll,",
        "and `compare/<asset>.png` one labelled row per variant.",
        "",
        "| variant | profile | repo | revision | steps | guidance | strength | seed |",
        "|---|---|---|---|---|---|---|---|",
    ]
    for variant in variants:
        profile = MODEL_PROFILES[variant.profile]
        strength = (f"{variant.strength:g}" if variant.strength is not None else
                    f"{profile.anchor_strength:g} (derived {profile.custom_strength:g})")
        lines.append(f"| {variant.label} | {profile.key} | {profile.repo} | `{profile.revision}` "
                     f"| {variant.steps} | {variant.guidance:g} | {strength} | {seed} |")
    lines += [
        "",
        f"Strength `0.35` is the profile default; the derived families ({custom}) use "
        "`0.55` unless a variant pins a strength.",
        "",
        "## Assets",
        "",
    ]
    for asset, kind, _ in resolved:
        if kind == "background":
            used = ", ".join(f"{variant.label}=txt2img" for variant in variants)
            lines.append(f"- `{asset}` (background stem, colour): {used}")
            continue
        stem = stems[asset]
        if stem in AUTHORED_SURFACES:
            lines.append(f"- `{asset}` (stem `{stem}`): authored base, no diffusion samples")
            continue
        family = FAMILY_OF.get(stem, stem)
        used = ", ".join(f"{variant.label}={_strength(variant, family):g}" for variant in variants)
        lines.append(f"- `{asset}` (stem `{stem}`, family `{family}`): {used}")
    return "\n".join(lines) + "\n"
