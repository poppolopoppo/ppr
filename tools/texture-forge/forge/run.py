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

from .anchors import BACKGROUND_SIZE, background_rgb
from .catalogue import Catalogue, Material, TextureBinding, _read_toml, authored_report
from .channels import PLANES, render
from .channels.albedo import _wrap_resize, background_rgba, lab_white, showcase_colour
from .channels.normal import lab_flat_normal, showcase_normal
from .diffusion import CacheColdError, GenerationContext, GenerationMode, generate
from .diffusion.models import DEFAULT_PROFILE, profile_of
from .diffusion.modes import anchor_plan
from .diffusion.replay import RunSampler, environment, recipe_hash
from .diffusion.sampler import Sampler, stable_seed
from .generation import authored_surface_base, prepare_terrain
from .paths import ForgePaths
from .structure import AUTHORED_SURFACES, FAMILY_OF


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


def _background_bindings(catalogue: Catalogue, names: list[str]) -> dict[str, TextureBinding]:
    bindings: dict[str, TextureBinding] = {}
    for name in dict.fromkeys(names):
        binding = catalogue.textures.get(name)
        if binding is None or binding.role != "colour" or not name.startswith("background_"):
            raise ValueError(f"unknown background {name!r}")
        bindings[name] = binding
    return bindings


def recipe_owners(catalogue: Catalogue) -> dict[str, Material]:
    return {stem: min(materials, key=lambda row: (row.ident != f"material_{stem}", row.ident))
            for stem, materials in _groups(catalogue, []).items()}


def _depth(calibration: dict, stem: str, mode: GenerationMode) -> float:
    value = calibration.get("normal_depth", {}).get(stem)
    if value is None:
        if mode is not GenerationMode.procedural:
            raise ValueError(f"calibration.toml: missing normal_depth.{stem}")
        return 0.235  # Established analytic normal depth for scratch previews.
    if not isinstance(value, (int, float)) or not math.isfinite(value) or not 0 < value <= 1:
        raise ValueError(f"calibration.toml: invalid normal_depth.{stem}")
    return float(value)


def _special_texture(binding, structure, mode, seed, calibration, sampler,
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
    if mode is not GenerationMode.procedural:
        if sampler is None:
            raise CacheColdError(f"{stem}: missing preview sampler")
        sampler.asset = stem
        base = background_rgb(sampler, stem, seed,
                              steps=profile.steps if steps is None else steps,
                              guidance=profile.guidance if guidance is None else guidance)
    else:
        base = generate(GenerationContext("cavern", seed=stable_seed(stem, seed),
                                          profile=profile, steps=steps, guidance=guidance), mode)
        base = _wrap_resize((np.clip(base, 0.0, 1.0) * 255.0).astype(np.uint8), BACKGROUND_SIZE)
    if raw_sink is not None:
        raw_sink(stem, base.astype(np.float32) / (255.0 if base.dtype == np.uint8 else 1.0))
    return background_rgba(base, structure / "backgrounds" / f"{stem}_alpha.png",
                           luminance, size=BACKGROUND_SIZE, feather=background_feather)


def _scratch_destination(paths: ForgePaths) -> None:
    output = paths.output_root
    protected = (paths.pack_root, paths.authoring_root, (paths.repo_root / "assets").resolve())
    if any(output.is_relative_to(root) or root.is_relative_to(output) for root in protected):
        raise ValueError("--output-dir must be separate from pack, authoring, and runtime assets")
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        raise ValueError("--output-dir must be absent or an empty scratch directory")


def _raw_writer(root: Path, paths: ForgePaths, profile, seed: int, provenance: dict):
    """Write one pre-finish anchor PNG and its provenance record."""
    protected = (paths.pack_root, paths.authoring_root, (paths.repo_root / "assets").resolve())
    if any(root.is_relative_to(path) or path.is_relative_to(root) for path in protected):
        raise ValueError("--save-raw must be separate from the pack, authoring, and runtime assets")
    if (root / "preview").resolve() != root / "preview":
        raise ValueError("--save-raw preview directory must not be a symlink")
    root.mkdir(parents=True, exist_ok=True)

    def write(name: str, anchor) -> None:
        from .anchors import anchor_strength

        family = FAMILY_OF.get(name, name)
        artifact = root / f"{name}.png"
        _write_png(artifact, (np.clip(anchor, 0, 1) * 255).astype(np.uint8), srgb=True)
        record = {
            "stem": name, "family": family,
            "model_profile": profile.key, "repo": profile.repo,
            "revision": profile.revision, "steps": profile.steps,
            "guidance": profile.guidance,
            "strength": (None if name in AUTHORED_SURFACES or name.startswith("background_")
                         else anchor_strength(profile, family)), "seed": seed,
            "sha256": hashlib.sha256(artifact.read_bytes()).hexdigest(), **provenance,
        }
        (root / f"{name}.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")

    return write


def generate_run(
    paths: ForgePaths, catalogue: Catalogue, *, requested: list[str], mode: GenerationMode,
    seed: int, model_dir: Path, cache_root: Path, background_feather: bool = False,
    model_source: dict | None = None, model_profile: str = DEFAULT_PROFILE,
    save_raw: Path | None = None, backgrounds: list[str] | None = None,
) -> None:
    _scratch_destination(paths)
    background_bindings = _background_bindings(catalogue, list(backgrounds or []))
    groups = {} if background_bindings else _groups(catalogue, requested)
    owners = recipe_owners(catalogue)
    anchor_indices = anchor_plan(groups)
    structure = paths.authoring_root / "structure"
    calibration_path = structure / "calibration.toml"
    calibration = _read_toml(calibration_path) if calibration_path.is_file() else {}
    profile = profile_of(model_profile)
    recipe = recipe_hash(paths, catalogue)
    sampler = reference = model = None
    model_revision = profile.record() | {"weights_sha256": None, "components": {}}
    if mode is GenerationMode.diffusion:
        from .diffusion.models import load_model

        model = load_model(model_dir=model_dir, profile=model_profile)
        model_revision = model.record()
    elif mode is GenerationMode.cached:
        sampler = RunSampler.replay(cache_root, seed=seed, recipe=recipe, profile=profile.record())
        model_revision = sampler.identity["model"]
    if model_source is not None:
        model_revision = {**model_revision, "source": dict(model_source)}

    local_environment = environment(gpu=model is not None)
    provenance = {"mode": mode.value, "recipe_sha256": recipe, "environment": local_environment,
                  "model": model_revision, "background_feather": background_feather}
    if sampler is not None:
        provenance["replay_environment"] = sampler.identity["environment"]
    raw_sink = (_raw_writer(save_raw.resolve(), paths, profile, seed, provenance)
                if save_raw is not None else None)
    if model is not None:
        sampler = RunSampler(Sampler(model), seed=seed, recipe=recipe, model=model_revision,
                             environment=local_environment,
                             directory=save_raw.resolve() / "preview" if save_raw is not None else None)
    if sampler is not None:
        reference = load_spec(str(paths.repo_root / "tools/texture-forge/reference_spec.json"))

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
            material = owners[stem]
            chosen.extend(row.ident for row in materials)
            colour = _binding(catalogue, material, "albedo_texture", "colour")
            normals = {
                binding for row in materials
                if (binding := _binding(catalogue, row, "normal_texture", "normal")) is not None
            }
            if stem == "lab_white" or stem.startswith("showcase_"):
                for binding in [colour, *sorted(normals, key=lambda row: row.key)]:
                    emit(binding, _special_texture(binding, structure, mode, seed, calibration, sampler,
                                                   background_feather=background_feather, profile=profile))
                continue

            hex_rgba = material.appearance.get("color_rgba")
            if not isinstance(hex_rgba, str) or re.fullmatch(r"[0-9a-fA-F]{8}", hex_rgba) is None:
                raise ValueError(f"{material.path}: expected an eight-digit color_rgba")
            depth = _depth(calibration, stem, mode)
            ctx = GenerationContext(stem, seed=seed, sampler=sampler,
                                    reference=reference, anchors=anchors, anchor_indices=anchor_indices,
                                    profile=profile)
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
            surface = catalogue.textures.get(f"arh_{stem}")
            if surface is not None and surface.role == "surface":
                for name in PLANES[2:]:
                    _write_png(generated / "planes" / stem / f"{name}.png", render(name, terrain),
                               srgb=name == "emissive")

        if background_bindings:
            for binding in background_bindings.values():
                emit(binding, _special_texture(binding, structure, mode, seed, calibration, sampler,
                                               background_feather=background_feather, profile=profile,
                                               raw_sink=raw_sink))
        elif not requested:
            for binding in catalogue.textures.values():
                name = Path(binding.source_basename).with_suffix(".png").name
                if binding.role != "surface" and generated / "textures" / name not in written:
                    emit(binding, _special_texture(binding, structure, mode, seed, calibration, sampler,
                                                   background_feather=background_feather, profile=profile,
                                                   raw_sink=raw_sink))

        record = {
            "schema_version": 1, "pack_id": catalogue.pack_id, "seed": seed, **provenance,
            "materials": chosen, "samples": sampler.calls if sampler else [],
            "recipes": {stem: {"owner": owners[stem].ident,
                               "descriptor_sha256": catalogue.descriptor_hashes[owners[stem].path]}
                        for stem in groups},
            "files": {path.relative_to(generated).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                      for path in sorted(generated.rglob("*.png"))},
        }
        (generated / "generation.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
        report = authored_report(catalogue, generated)
        (generated / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            output.rmdir()
        generated.rename(output)
