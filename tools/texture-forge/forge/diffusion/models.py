"""Open the pinned local SDXL-Turbo checkpoint for a diffusion run."""

import hashlib
import os
from dataclasses import dataclass
from pathlib import Path


# Only the four fp16 components loaded by the pipeline, in digest order.
_WEIGHT_HASHES = {
    "text_encoder/model.fp16.safetensors": "660c6f5b1abae9dc498ac2d21e1347d2abdb0cf6c0c0c8576cd796491d9a6cdd",
    "text_encoder_2/model.fp16.safetensors": "ec310df2af79c318e24d20511b601a591ca8cd4f1fce1d8dff822a356bcdb1f4",
    "unet/diffusion_pytorch_model.fp16.safetensors": "48fa46161a745f48d4054df3fe13804ee255486bca893403b60373c188fd1bdb",
    "vae/diffusion_pytorch_model.fp16.safetensors": "02ee4bd18e5d16e7fe5fc5b85b4aefa2cba6db28897f674226c9d6ddd2f34f06",
}


@dataclass(frozen=True)
class ModelContext:
    directory: Path
    weights_sha256: str
    low_vram: bool
    key = "sdxl-turbo"
    device = "cuda"
    has_cuda = True
    cpu_mode = False
    native_size = 512
    default_steps = 3
    default_guidance = 0.7

    def key_dir(self) -> str:
        return str(self.directory)


def load_model(*, model_dir: Path) -> ModelContext:
    index = model_dir / "model_index.json"
    if not index.is_file():
        raise FileNotFoundError(f"{index}: missing local SDXL-Turbo checkpoint")

    fingerprint = hashlib.sha256()
    for relative, expected in _WEIGHT_HASHES.items():
        path = model_dir / relative
        digest = hashlib.sha256()
        with path.open("rb") as weights:
            for block in iter(lambda: weights.read(8 * 1024 * 1024), b""):
                digest.update(block)
        if digest.hexdigest() != expected:
            raise ValueError(f"{path}: SHA-256 mismatch for pinned SDXL-Turbo weights")
        fingerprint.update(f"{relative}\0{expected}\n".encode("ascii"))

    os.environ.setdefault("CUBLAS_WORKSPACE_CONFIG", ":4096:8")
    import torch

    if not torch.cuda.is_available():
        raise RuntimeError("diffusion mode requires CUDA")

    torch.use_deterministic_algorithms(True)
    torch.backends.cuda.matmul.allow_tf32 = False
    torch.backends.cudnn.allow_tf32 = False
    torch.backends.cudnn.benchmark = False
    free_bytes, _ = torch.cuda.mem_get_info()
    return ModelContext(model_dir, fingerprint.hexdigest(), free_bytes < 7.5 * (1 << 30))
