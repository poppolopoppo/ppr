"""Generate a complete scratch input set from final-schema registrations."""

import hashlib
import json
import math
import re
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image, PngImagePlugin

from pprlib.quality import load_spec

from .anchors import background_rgb, load_rgb
from .catalogue import Catalogue, Material, TextureBinding, _read_toml, authored_report
from .channels import PLANES, render
from .channels.albedo import background_rgba, lab_white, showcase_colour
from .channels.normal import lab_flat_normal, showcase_normal
from .diffusion import CacheColdError, GenerationContext, GenerationMode, generate
from .diffusion.models import DEFAULT_PROFILE, profile_of
from .diffusion.revision import cache_revision
from .diffusion.sampler import Sampler, stable_seed
from .generation import authored_surface_base, prepare_terrain
from .paths import ForgePaths
from .structure import AUTHORED_SURFACES, FAMILY_OF


# Bump when the background RGB sampler or pipeline changes without changing its
# prompt or seed.
BACKGROUND_REVISION = 3


class _RecordingSampler:
    def __init__(self, sampler: Sampler):
        self.sampler = sampler
        self.asset = ""
        self.calls = []

    def txt2img(self, prompts, size, seeds, steps, guidance, negative):
        result = self.sampler.txt2img(prompts, size, seeds, steps, guidance, negative)
        self.calls.append({"asset": self.asset, "operation": "txt2img", "seeds": list(seeds)})
        return result

    def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
        result = self.sampler.img2img(prompts, init, size, seeds, steps, guidance, strength, negative)
        self.calls.append({"asset": self.asset, "operation": "img2img", "seeds": list(seeds)})
        return result


def _write_png(path: Path, pixels, *, srgb: bool) -> None:
    profile = PngImagePlugin.PngInfo()
    if srgb:
        profile.add(b"sRGB", b"\0")
    else:
        profile.add(b"gAMA", (100_000).to_bytes(4, "big"))
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(pixels).save(path, pnginfo=profile)


def _binding(catalogue: Catalogue, material: Material, field: str, role: str) -> TextureBinding | None:
    reference = material.appearance.get(field)
    if reference is None:
        return None

    owner, separator, key = reference.rpartition(":")
    binding = catalogue.textures.get(key)
    if (separator and owner != catalogue.pack_id) or binding is None or binding.role != role:
        raise ValueError(f"{material.path}: invalid local {field} reference {reference!r}")
    return binding


def _groups(catalogue: Catalogue, requested: list[str]):
    stems = catalogue.colour_stems()
    groups: dict[str, list[Material]] = {}
    for ident in dict.fromkeys(requested or sorted(stems)):
        if ident not in catalogue.materials:
            raise ValueError(f"unknown material {ident!r}")
        if ident not in stems:
            raise ValueError(f"{ident}: material has no local colour texture to generate")
        groups.setdefault(stems[ident], []).append(catalogue.material(ident))
    return groups


def _depth(calibration: dict, stem: str, mode: GenerationMode) -> float:
    value = calibration.get("normal_depth", {}).get(stem)
    if value is None:
        if mode is GenerationMode.diffusion:
            raise ValueError(f"calibration.toml: missing normal_depth.{stem}")
        return 0.235  # Established analytic normal depth for scratch previews.
    if not isinstance(value, (int, float)) or not math.isfinite(value) or not 0 < value <= 1:
        raise ValueError(f"calibration.toml: invalid normal_depth.{stem}")
    return float(value)


def background_cache_path(cache_root: Path, stem: str) -> Path:
    """Versioned path for one cached background RGB preview."""
    return cache_root / f"bg__{stem}__{cache_revision('background', BACKGROUND_REVISION)}.png"


def _special_texture(binding, structure, mode, seed, calibration, sampler, cache_root,
                     *, background_feather: bool = False, profile=None,
                     steps: int | None = None, guidance: float | None = None,
                     raw_sink=None):
    from .diffusion.models import MODEL_PROFILES

    profile = MODEL_PROFILES[DEFAULT_PROFILE] if profile is None else profile
    stem = Path(binding.source_basename).stem
    if stem == "lab_white" and binding.role == "colour":
        return lab_white()
    if stem == "lab_flat_normal" and binding.role == "normal":
        return lab_flat_normal()
    if stem.startswith("showcase_"):
        source = structure / "showcase" / f"{stem}.png"
        return showcase_colour(source) if binding.role == "colour" else showcase_normal(source)
    if not stem.startswith("background") or binding.role != "colour":
        raise ValueError(f"{binding.descriptor_path}: no generation recipe or material binding for {stem}")

    luminance = calibration.get("background_luminance", {}).get(stem)
    if luminance is None:
        raise ValueError(f"calibration.toml: missing background_luminance.{stem}")
    if mode is GenerationMode.diffusion:
        sampler.asset = stem
        base = background_rgb(sampler, stem, seed,
                              steps=profile.steps if steps is None else steps,
                              guidance=profile.guidance if guidance is None else guidance)
    elif mode is GenerationMode.cached:
        path = background_cache_path(cache_root, stem)
        try:
            base = load_rgb(path)
        except FileNotFoundError as error:
            raise CacheColdError(f"{stem}: missing background anchor {path}") from error
    else:
        base = generate(GenerationContext("cavern", seed=stable_seed(stem, seed),
                                          profile=profile, steps=steps, guidance=guidance), mode)
    if raw_sink is not None:
        raw_sink(stem, base)
    return background_rgba(base, structure / "backgrounds" / f"{stem}_alpha.png",
                           luminance, feather=background_feather)


def _scratch_destination(paths: ForgePaths) -> None:
    output = paths.output_root
    protected = (paths.pack_root, paths.authoring_root, (paths.repo_root / "assets").resolve())
    if any(output.is_relative_to(root) or root.is_relative_to(output) for root in protected):
        raise ValueError("--output-dir must be separate from pack, authoring, and runtime assets")
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        raise ValueError("--output-dir must be absent or an empty scratch directory")


def _raw_writer(root: Path, paths: ForgePaths, profile, seed: int):
    """Write one pre-finish anchor PNG and its provenance record."""
    protected = (paths.pack_root, paths.authoring_root, (paths.repo_root / "assets").resolve())
    if any(root.is_relative_to(path) or path.is_relative_to(root) for path in protected):
        raise ValueError("--save-raw must be separate from the pack, authoring, and runtime assets")
    root.mkdir(parents=True, exist_ok=True)

    def write(name: str, anchor) -> None:
        from .anchors import anchor_strength

        family = FAMILY_OF.get(name, name)
        _write_png(root / f"{name}.png",
                   (np.clip(anchor, 0, 1) * 255).astype(np.uint8), srgb=True)
        record = {
            "stem": name, "family": family,
            "model_profile": profile.key, "repo": profile.repo,
            "revision": profile.revision, "steps": profile.steps,
            "guidance": profile.guidance,
            "strength": anchor_strength(profile, family), "seed": seed,
        }
        (root / f"{name}.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")

    return write


def generate_run(
    paths: ForgePaths, catalogue: Catalogue, *, requested: list[str], mode: GenerationMode,
    seed: int, model_dir: Path, cache_root: Path, background_feather: bool = False,
    model_source: dict | None = None, model_profile: str = DEFAULT_PROFILE,
    save_raw: Path | None = None,
) -> None:
    _scratch_destination(paths)
    groups = _groups(catalogue, requested)
    structure = paths.authoring_root / "structure"
    calibration_path = structure / "calibration.toml"
    calibration = _read_toml(calibration_path) if calibration_path.is_file() else {}
    sampler = reference = model = None
    if mode is GenerationMode.diffusion:
        from .diffusion.models import load_model

        model = load_model(model_dir=model_dir, profile=model_profile)
        sampler = _RecordingSampler(Sampler(model))
        reference = load_spec(str(paths.repo_root / "tools/texture-forge/reference_spec.json"))
    profile = profile_of(model_profile)
    model_revision = {
        "name": profile.key, "repo": profile.repo, "revision": profile.revision,
        "steps": profile.steps, "guidance": profile.guidance,
        "weights_sha256": model.weights_sha256 if model is not None else None,
        "components": dict(model.component_hashes) if model is not None else {},
    }
    if model_source is not None:
        model_revision = {**model_revision, "source": dict(model_source)}
    raw_sink = _raw_writer(save_raw.resolve(), paths, profile, seed) if save_raw is not None else None

    output = paths.output_root
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-generate-", dir=output.parent) as temporary:
        scratch = Path(temporary)
        generated = scratch / "generated"
        generated.mkdir()
        written = set()
        anchors = {}
        chosen = []

        def emit(binding, pixels):
            name = Path(binding.source_basename).with_suffix(".png").name
            path = generated / "textures" / name
            if path not in written:
                _write_png(path, pixels, srgb=binding.role == "colour")
                written.add(path)

        for stem, materials in groups.items():
            material = min(materials, key=lambda row: (row.ident != f"material_{stem}", row.ident))
            chosen.extend(row.ident for row in materials)
            colour = _binding(catalogue, material, "albedo_texture", "colour")
            normals = {
                binding for row in materials
                if (binding := _binding(catalogue, row, "normal_texture", "normal")) is not None
            }
            if stem == "lab_white" or stem.startswith("showcase_"):
                for binding in [colour, *sorted(normals, key=lambda row: row.key)]:
                    emit(binding, _special_texture(binding, structure, mode, seed, calibration, sampler,
                                                   cache_root, background_feather=background_feather,
                                                   profile=profile))
                continue

            hex_rgba = material.appearance.get("color_rgba")
            if not isinstance(hex_rgba, str) or re.fullmatch(r"[0-9a-fA-F]{8}", hex_rgba) is None:
                raise ValueError(f"{material.path}: expected an eight-digit color_rgba")
            depth = _depth(calibration, stem, mode)
            ctx = GenerationContext(stem, seed=seed, cache_root=cache_root, sampler=sampler,
                                    reference=reference, anchors=anchors, profile=profile)
            if sampler is not None:
                sampler.asset = stem
            base = authored_surface_base(paths.repo_root, scratch / "bases", stem, ctx.size) \
                if stem in AUTHORED_SURFACES else None
            terrain = prepare_terrain(
                ctx, mode, target_hex="#" + hex_rgba[:6].upper(),
                roughness=float(material.appearance.get("roughness", 1.0)),
                normal_depth=depth, authored_base=base, raw_sink=raw_sink,
            )
            emit(colour, render("albedo", terrain))
            if normals:
                pixels = render("normal", terrain)
                for normal in sorted(normals, key=lambda row: row.key):
                    emit(normal, pixels)
            for name in PLANES[2:]:
                _write_png(generated / "planes" / stem / f"{name}.png", render(name, terrain), srgb=name == "emissive")

        if not requested:
            for binding in catalogue.textures.values():
                name = Path(binding.source_basename).with_suffix(".png").name
                if binding.role != "surface" and generated / "textures" / name not in written:
                    emit(binding, _special_texture(binding, structure, mode, seed, calibration, sampler,
                                                   cache_root, background_feather=background_feather,
                                                   profile=profile))

        record = {
            "schema_version": 1, "pack_id": catalogue.pack_id, "mode": mode.value, "seed": seed,
            "materials": chosen, "model": model_revision, "samples": sampler.calls if sampler else [],
            "files": {path.relative_to(generated).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                      for path in sorted(generated.rglob("*.png"))},
        }
        (generated / "generation.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
        report = authored_report(catalogue, generated)
        (generated / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            output.rmdir()
        generated.rename(output)
