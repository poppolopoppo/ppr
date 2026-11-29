"""pprdif.models
================
Singleton diffusion-model context.

Loads from the LOCAL weight directories (weights are downloaded once
elsewhere; never at generation time):
    .models/sdxl-turbo            (primary)
    .models/stable-diffusion-v1-5 (fallback)

Loading rules (env-verified):
  * variant="fp16" + torch_dtype=torch.float16 (files are *_fp16.safetensors)
  * free-VRAM probe < 7.5 GB -> accelerate sequential CPU offload +
    attention slicing + VAE slicing (model-level offload OOMs SDXL-Turbo
    alongside the desktop compositor's ~1.7 GB)
  * no CUDA / torch absent -> graceful CPU mode (caller raises step count)

torch/diffusers are imported lazily inside load_model() so importing this
module stays cheap and torch-free.
"""
from __future__ import annotations

import os
from typing import Optional

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODELS_DIR = os.path.join(HERE, ".models")
HF_HOME = os.path.join(MODELS_DIR, "hf")

# model key -> (local dir, native size, default steps, default guidance)
PROFILES = {
    "sdxl-turbo": (os.path.join(MODELS_DIR, "sdxl-turbo"), 512, 3, 0.7),
    "sd15": (os.path.join(MODELS_DIR, "stable-diffusion-v1-5"), 512, 20, 7.5),
}
MODEL_ORDER = ["sdxl-turbo", "sd15"]


def _weights_ready(key: str) -> bool:
    d = PROFILES[key][0]
    return os.path.isdir(d) and any(
        f.endswith(".safetensors") for f in os.listdir(d))


def pick_model(requested: Optional[str] = None) -> Optional[str]:
    """Resolve a model key with the offload ladder: requested else
    sdxl-turbo -> sd15; None when no local weights exist at all."""
    if requested:
        if requested not in PROFILES:
            raise ValueError(f"unknown model {requested!r}")
        if not _weights_ready(requested):
            raise FileNotFoundError(
                f"weights missing under {PROFILES[requested][0]}")
        return requested
    for key in MODEL_ORDER:
        if _weights_ready(key):
            return key
    return None


class ModelContext:
    """Holds the loaded model key/params; pipelines live in the Sampler.

    (Pipelines are built in pprdif.sampler with the exact verified recipe;
    this context just carries the resolved weights dir + VRAM decision.)
    """

    def __init__(self, key: str, device: str, low_vram: bool):
        self.key = key
        self.device = device
        self.has_cuda = device == "cuda"
        self.cpu_mode = device == "cpu"
        self.low_vram = low_vram
        self.profile = PROFILES[key]

    def key_dir(self) -> str:
        return PROFILES[self.key][0]

    @property
    def native_size(self) -> int:
        return self.profile[1]

    @property
    def default_steps(self) -> int:
        return self.profile[2] * (3 if self.cpu_mode else 1)

    @property
    def default_guidance(self) -> float:
        return self.profile[3]


_ctx: Optional[ModelContext] = None


def probe_vram_gb() -> float:
    """Free VRAM in GB, 0.0 when CUDA is unavailable."""
    try:
        import torch
        if not torch.cuda.is_available():
            return 0.0
        free, _total = torch.cuda.mem_get_info()
        return free / (1 << 30)
    except Exception:
        return 0.0


def load_model(requested: Optional[str] = None, verbose: bool = True
               ) -> ModelContext:
    """Resolve the chosen model key + VRAM ladder decision (no pipeline load
    itself; pprdif.sampler builds pipelines with the verified recipe)."""
    global _ctx
    if _ctx is not None:
        return _ctx
    key = pick_model(requested)
    if key is None:
        raise FileNotFoundError(
            "no local diffusion weights under .models/ — run the weights "
            "setup, or use --dry for the CPU-only plumbing test")
    os.environ.setdefault("HF_HOME", HF_HOME)

    import torch
    # probe BEFORE any pipeline occupies VRAM
    free_gb = probe_vram_gb()
    has_cuda = torch.cuda.is_available() and free_gb > 0.0
    low_vram = has_cuda and free_gb < 7.5
    device = "cuda" if has_cuda else "cpu"
    if verbose:
        if has_cuda:
            print(f"[model] {key}: cuda free {free_gb:.1f} GB"
                  + (" -> sequential offload ladder" if low_vram else ""))
        else:
            print(f"[model] {key}: no CUDA — CPU mode (steps raised, slower)")
    _ctx = ModelContext(key, device, low_vram)
    return _ctx


def reset_model():
    """Drop the singleton (used by tests / model switches)."""
    global _ctx
    _ctx = None
