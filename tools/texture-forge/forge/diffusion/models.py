"""Open a pinned local SDXL checkpoint for a diffusion run.

Two profiles are supported: the distilled Turbo model used by the shipped
pipeline, and the SDXL base model the owner reviews against it. A profile pins
the repository revision and the sampling schedule; Turbo additionally pins the
four fp16 component hashes, while base records the hashes it verified so the
run provenance identifies the exact weights.
"""

import hashlib
import os
from dataclasses import dataclass, field
from pathlib import Path


# The four fp16 components loaded by the pipeline, in digest order.
_WEIGHT_HASHES = {
    "text_encoder/model.fp16.safetensors": "660c6f5b1abae9dc498ac2d21e1347d2abdb0cf6c0c0c8576cd796491d9a6cdd",
    "text_encoder_2/model.fp16.safetensors": "ec310df2af79c318e24d20511b601a591ca8cd4f1fce1d8dff822a356bcdb1f4",
    "unet/diffusion_pytorch_model.fp16.safetensors": "48fa46161a745f48d4054df3fe13804ee255486bca893403b60373c188fd1bdb",
    "vae/diffusion_pytorch_model.fp16.safetensors": "02ee4bd18e5d16e7fe5fc5b85b4aefa2cba6db28897f674226c9d6ddd2f34f06",
}

# Both repositories ship the same four fp16 components under these names.
_SDXL_COMPONENTS = tuple(_WEIGHT_HASHES)


@dataclass(frozen=True)
class ModelProfile:
    """One pinned checkpoint plus the schedule the forge samples it with."""

    key: str
    repo: str
    revision: str
    steps: int
    guidance: float
    anchor_strength: float
    custom_strength: float
    augment_strength: float
    weights: dict[str, str] | None = None
    env_var: str = ""
    local_dir: str = ""
    shared_dir: str = ""
    licence: str | None = None

    def record(self) -> dict:
        result = {"name": self.key, "repo": self.repo, "revision": self.revision,
                  "steps": self.steps, "guidance": self.guidance}
        if self.licence:
            result["licence"] = {"name": self.licence,
                                 "url": f"https://huggingface.co/{self.repo}/blob/{self.revision}/LICENSE.md"}
        if self.weights is not None:
            result["components"] = dict(self.weights)
        return result


MODEL_PROFILES = {
    "turbo": ModelProfile(
        key="turbo",
        repo="stabilityai/sdxl-turbo",
        revision="71153311d3dbb46851df1931d3ca6e939de83304",
        steps=4,
        guidance=1.0,
        anchor_strength=0.35,
        custom_strength=0.55,
        augment_strength=0.38,
        weights=_WEIGHT_HASHES,
        env_var="PPR_SDXL_TURBO",
        local_dir="tools/.models/sdxl-turbo",
        shared_dir="/home/bek/Projects/textures/.models/sdxl-turbo",
        licence="Stability AI Community License Agreement (July 5, 2024)",
    ),
    "sdxl-base": ModelProfile(
        key="sdxl-base",
        repo="stabilityai/stable-diffusion-xl-base-1.0",
        revision="462165984030d82259a11f4367a4eed129e94a7b",
        steps=24,
        guidance=4.0,
        anchor_strength=0.35,
        custom_strength=0.55,
        augment_strength=0.38,
        weights=None,
        env_var="PPR_SDXL_BASE",
        local_dir="tools/.models/stable-diffusion-xl-base-1.0",
        shared_dir="/home/bek/Projects/textures/.models/stable-diffusion-xl-base-1.0",
    ),
}

DEFAULT_PROFILE = "turbo"


def profile_of(name: str | None) -> ModelProfile:
    """Resolve a profile name; `None` selects the default."""
    key = DEFAULT_PROFILE if name is None else name
    try:
        return MODEL_PROFILES[key]
    except KeyError:
        raise ValueError(
            f"unknown model profile {key!r}; expected one of {', '.join(sorted(MODEL_PROFILES))}"
        ) from None


@dataclass(frozen=True)
class ModelContext:
    directory: Path
    weights_sha256: str
    low_vram: bool
    profile: ModelProfile = field(default_factory=lambda: MODEL_PROFILES[DEFAULT_PROFILE])
    component_hashes: dict[str, str] = field(default_factory=dict)
    input_hashes: dict[str, str] = field(default_factory=dict)
    key = "sdxl-turbo"
    device = "cuda"
    has_cuda = True
    cpu_mode = False
    native_size = 512

    def key_dir(self) -> str:
        return str(self.directory)

    def record(self) -> dict:
        return self.profile.record() | {
            "weights_sha256": self.weights_sha256, "components": self.component_hashes,
            "inputs": self.input_hashes, "low_vram": self.low_vram,
        }


def _verify_components(model_dir: Path, profile: ModelProfile) -> tuple[dict[str, str], str]:
    """Check presence (and, when pinned, the digest) of every fp16 component."""
    index = model_dir / "model_index.json"
    if not index.is_file():
        raise FileNotFoundError(
            f"{index}: missing local {profile.key} checkpoint ({profile.repo}@{profile.revision})")
    hashes = {}
    fingerprint = hashlib.sha256()
    for relative in _SDXL_COMPONENTS:
        path = model_dir / relative
        if not path.is_file():
            raise FileNotFoundError(f"{path}: missing {profile.key} component")
        digest = hashlib.sha256()
        with path.open("rb") as weights:
            for block in iter(lambda: weights.read(8 * 1024 * 1024), b""):
                digest.update(block)
        actual = digest.hexdigest()
        expected = (profile.weights or {}).get(relative)
        if expected is not None and actual != expected:
            raise ValueError(f"{path}: SHA-256 mismatch for pinned {profile.key} weights")
        hashes[relative] = actual
        fingerprint.update(f"{relative}\0{actual}\n".encode("ascii"))
    return hashes, fingerprint.hexdigest()


def load_model(*, model_dir: Path, profile: str | None = DEFAULT_PROFILE) -> ModelContext:
    selected = profile_of(profile)
    component_hashes, fingerprint = _verify_components(model_dir, selected)
    model_inputs = ["model_index.json"]
    for name in ("text_encoder", "text_encoder_2", "unet", "vae", "scheduler", "tokenizer", "tokenizer_2"):
        model_inputs.extend(path.relative_to(model_dir).as_posix() for path in (model_dir / name).iterdir()
                            if path.is_file() and path.suffix in (".json", ".txt"))
    input_hashes = {name: hashlib.sha256((model_dir / name).read_bytes()).hexdigest()
                    for name in sorted(model_inputs)}

    os.environ.setdefault("CUBLAS_WORKSPACE_CONFIG", ":4096:8")
    import torch

    if not torch.cuda.is_available():
        raise RuntimeError("diffusion mode requires CUDA")

    torch.use_deterministic_algorithms(True)
    torch.backends.cuda.matmul.allow_tf32 = False
    torch.backends.cudnn.allow_tf32 = False
    torch.backends.cudnn.benchmark = False
    free_bytes, _ = torch.cuda.mem_get_info()
    return ModelContext(model_dir, fingerprint, free_bytes < 7.5 * (1 << 30),
                        selected, component_hashes, input_hashes)
