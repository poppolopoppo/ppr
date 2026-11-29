"""pprdif.sampler
================
Seamless sampling on top of the loaded model context.

Seamlessness: every nn.Conv2d in the U-Net and VAE forward path is switched
to padding_mode='circular'. PyTorch applies that mode during forward
(`torch/nn/modules/conv.py`), so the attribute can simply be set. Two VAE
details still need explicit handling:

* `Downsample2D` appends one *zero* row and column and then runs an unpadded
  stride-2 convolution, so its kernel starts at input index ``2j``
  (`diffusers/models/downsampling.py`). Rebuilding the conv with padding 1
  would shift that phase; instead the module is wrapped so only the
  right/bottom extension becomes the wrapped neighbour, leaving the
  convolution, weights and stride untouched.
* Nothing else in the encoder/decoder reads outside the tile.

Only the U-Net and VAE are touched: text encoders carry no spatial structure,
and circular padding there would be meaningless.

Torch/diffusers are imported lazily at first use, so `import pprdif.sampler`
stays torch-free (GPU stage runs only in the main process).
"""
from __future__ import annotations

from typing import Dict, List, Optional, Sequence

import numpy as np


def make_circular_convs(module) -> int:
    """Set padding_mode='circular' on every nn.Conv2d under `module`.

    PyTorch's Conv2d checks `padding_mode` during the forward pass and pads
    the input itself, so no module rebuild is needed. Returns the count.
    """
    import torch

    count = 0
    for mod in module.modules():
        if isinstance(mod, torch.nn.Conv2d) and mod.padding_mode != "circular":
            mod.padding_mode = "circular"
            count += 1
    return count


def _zero_extension_downsamplers(module) -> list:
    """`Downsample2D` modules that append a zero row and column before conv."""
    return [mod for mod in module.modules()
            if type(mod).__name__ == "Downsample2D"
            and getattr(mod, "use_conv", False)
            and getattr(mod, "padding", None) == 0
            and getattr(mod, "norm", None) is None]


def make_wrapped_downsamplers(module) -> tuple[int, int]:
    """Change a VAE downsampler's right/bottom extension to circular.

    `Downsample2D` appends one zero row and column and then runs an unpadded
    stride-2 convolution, so its kernel starts at input index 2j. That
    extension is the only part of the module that reads outside the tile.
    The module's own forward, weights, stride, kernel and phase are kept; only
    the extension becomes the wrapped neighbour. Returns
    ``(wrapped, expected)`` so the caller can fail closed.
    """
    import torch.nn.functional as F

    expected = _zero_extension_downsamplers(module)
    for mod in expected:
        original_forward = mod.forward

        def wrapped_forward(hidden_states, *args, _forward=original_forward,
                            **kwargs):
            extended = F.pad(hidden_states, (0, 1, 0, 1), mode="circular")
            return _forward(extended, *args, **kwargs)

        mod.forward = wrapped_forward
        # the extension now happens above; suppress the module's zero pad
        mod.padding = 1
        mod._ppr_wrapped_extension = True

    wrapped = sum(1 for mod in module.modules()
                  if getattr(mod, "_ppr_wrapped_extension", False))
    return wrapped, len(expected)


def make_circular_vae(vae) -> tuple[int, int, int]:
    """Circularise a VAE; returns (convs, downsamplers, expected downsamplers)."""
    convs = make_circular_convs(vae)
    wrapped, expected = make_wrapped_downsamplers(vae)
    return convs, wrapped, expected


def _require_wrapped(pipe) -> None:
    """Fail closed unless the U-Net and every expected VAE boundary is wrapped."""
    convs = make_circular_convs(pipe.unet)
    vae_convs, downsamplers, expected = make_circular_vae(pipe.vae)
    if not convs or not vae_convs or expected == 0 or downsamplers != expected:
        raise RuntimeError(
            f"{type(pipe).__name__}: circular patch incomplete "
            f"(unet convs {convs}, vae convs {vae_convs}, "
            f"downsamplers {downsamplers}/{expected})")


def _apply_lowvram(pipe, tight: bool):
    """Verified VRAM ladder: sequential offload + attention/VAE slicing."""
    if tight:
        import accelerate  # noqa: F401
        pipe.enable_sequential_cpu_offload()
    if hasattr(pipe, "enable_attention_slicing"):
        pipe.enable_attention_slicing(2)
    if hasattr(pipe, "enable_vae_slicing"):
        pipe.enable_vae_slicing()
    try:
        pipe.vae.enable_slicing()
    except Exception:
        pass
    try:
        pipe.vae.enable_tiling()
    except Exception:
        pass


def to_np_batch(images) -> np.ndarray:
    """diffusers image batch -> float32 HWC numpy batch in [0, 1]."""
    out = [np.asarray(im.convert("RGB")).astype(np.float32) / 255.0
           for im in images]
    return np.stack(out) if out else np.zeros((0, 1, 1, 3), np.float32)


def stable_seed(*parts) -> int:
    """Reproducible hash (material, variant_k, seed) -> uint31."""
    import hashlib
    h = hashlib.md5("|".join(str(p) for p in parts).encode()).hexdigest()
    return int(h[:8], 16) >> 1


def _gen(seed: int, device: str):
    import torch
    return torch.Generator(device).manual_seed(int(seed))


class Sampler:
    """Batched txt2img / img2img over the local fp16 weights.

    The img2img pipeline is constructed lazily on first img2img call (same
    local dir, variant='fp16', float16), circular-patched and low-VRAM
    dressed identically to the txt2img pipeline.
    """

    def __init__(self, ctx, seamless: bool = True):
        import torch
        from diffusers import AutoPipelineForText2Image

        self.ctx = ctx
        self.seamless = seamless
        self.t2i = AutoPipelineForText2Image.from_pretrained(
            ctx.key_dir(), variant="fp16", torch_dtype=torch.float16,
            use_safetensors=True, local_files_only=True)
        self.i2i = None
        if seamless:
            _require_wrapped(self.t2i)
        if torch.cuda.is_available() and ctx.has_cuda:
            if not ctx.low_vram:
                self.t2i.to("cuda")
            _apply_lowvram(self.t2i, ctx.low_vram)

    def _get_i2i(self):
        if self.i2i is None:
            import torch
            from diffusers import AutoPipelineForImage2Image as AutoPipelineForImg2Img
            self.i2i = AutoPipelineForImg2Img.from_pretrained(
                self.ctx.key_dir(), variant="fp16",
                torch_dtype=torch.float16, use_safetensors=True, local_files_only=True)
            if hasattr(self.t2i, "set_progress_bar_config"):
                self.i2i.set_progress_bar_config(disable=True)
            if self.seamless:
                _require_wrapped(self.i2i)
            if torch.cuda.is_available() and self.ctx.has_cuda:
                if not self.ctx.low_vram:
                    self.i2i.to("cuda")
                _apply_lowvram(self.i2i, self.ctx.low_vram)
        return self.i2i

    # ------------------------------------------------------------------
    def txt2img(self, prompts: Sequence[str], size: int,
                seeds: Sequence[int], steps: int, guidance: float,
                negative: str = "") -> np.ndarray:
        import torch
        gen = [_gen(s, self.ctx.device) for s in seeds]
        with torch.inference_mode():
            img = self.t2i(
                prompt=list(prompts),
                negative_prompt=[negative] * len(prompts),
                num_inference_steps=steps, guidance_scale=float(guidance),
                height=size, width=size, generator=gen).images
        return to_np_batch(img)

    def img2img(self, prompts: Sequence[str], init: np.ndarray, size: int,
                seeds: Sequence[int], steps: int, guidance: float,
                strength: float, negative: str = "") -> np.ndarray:
        import torch
        from PIL import Image as PILImage
        pipe = self._get_i2i()
        init_img = PILImage.fromarray(
            (np.clip(init, 0, 1) * 255).astype(np.uint8)).resize(
            (size, size), PILImage.LANCZOS)
        gen = [_gen(s, self.ctx.device) for s in seeds]
        with torch.inference_mode():
            img = pipe(
                prompt=list(prompts),
                negative_prompt=[negative] * len(prompts),
                image=[init_img] * len(prompts), strength=float(strength),
                num_inference_steps=steps, guidance_scale=float(guidance),
                generator=gen).images
        return to_np_batch(img)


def sample_variants(sampler: Sampler, prompts: Dict[str, str], negative: str,
                    material: str, size: int, seed: int, steps: int,
                    guidance: float, strength: float,
                    init: Optional[np.ndarray], n_images: int = 5,
                    batch_cap: int = 1) -> np.ndarray:
    """Generate n_images (4 variants + master full-bleed) for one material.

    Seeds are stable-hash(material, k, seed) -> reproducible manifest-level.
    Leading images are batched (<= batch_cap, VRAM-limited) sharing the one
    init crop so the micro-variants of a material stay style-coherent.
    """
    seeds = [stable_seed(material, k, seed) for k in range(n_images)]
    chunks: List[np.ndarray] = []
    for i in range(0, n_images, batch_cap):
        bs = seeds[i:i + batch_cap]
        pr = [prompts[material]] * len(bs)
        if init is not None and strength > 0:
            chunks.append(sampler.img2img(pr, init, size, bs, steps,
                                          guidance, strength, negative))
        else:
            chunks.append(sampler.txt2img(pr, size, bs, steps, guidance,
                                          negative))
    return np.concatenate(chunks, axis=0)
