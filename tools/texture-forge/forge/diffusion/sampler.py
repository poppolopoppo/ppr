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

import types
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


def _required_downsamplers(module) -> list:
    """Every `Downsample2D` that appends its own right/bottom extension.

    Membership comes from the module's original configuration (`use_conv` and
    `padding == 0`), which wrapping never changes, so repeated calls see the
    same required set and coverage is a final-state question rather than a
    mutation count.
    """
    return [(name, mod) for name, mod in module.named_modules()
            if type(mod).__name__ == "Downsample2D"
            and getattr(mod, "use_conv", False)
            and getattr(mod, "padding", None) == 0]


def _wrapped_downsample_forward(self, hidden_states, *args, **kwargs):
    """Wrapped right/bottom extension, then the module's own convolution."""
    import torch.nn.functional as F

    extended = F.pad(hidden_states, (0, 1, 0, 1), mode="circular")
    return self.conv(extended)


def make_wrapped_downsamplers(module) -> tuple[int, int]:
    """Wrap the right/bottom extension of every required downsampler.

    `Downsample2D` appends one zero row and column and then runs an unpadded
    stride-2 convolution, so its kernel starts at input index 2j. That
    extension is the only part of the module that reads outside the tile; the
    convolution, weights, bias, stride and phase are untouched and only the
    extension becomes the wrapped neighbour.

    Returns ``(wrapped, required)`` as final-state totals: `required` counts
    every zero-extension downsampler present and `wrapped` how many carry the
    wrapped extension, so both are the same on every call. A required module
    whose inner norm would run after the extension (before normalising) cannot
    be wrapped and is rejected by name instead of being dropped from the
    denominator.
    """
    required = _required_downsamplers(module)
    unsupported = [name for name, mod in required
                   if getattr(mod, "norm", None) is not None]
    if unsupported:
        raise RuntimeError(
            "Downsample2D extension cannot be wrapped (inner norm): "
            + ", ".join(unsupported))

    for _, mod in required:
        if not getattr(mod, "_ppr_wrapped_extension", False):
            mod.forward = types.MethodType(_wrapped_downsample_forward, mod)
            mod._ppr_wrapped_extension = True

    wrapped = sum(1 for _, mod in required
                  if getattr(mod, "_ppr_wrapped_extension", False))
    return wrapped, len(required)


def make_circular_vae(vae) -> tuple[int, int, int]:
    """Circularise a VAE; returns (convs changed, wrapped, required).

    The downsampler totals are final-state counts and are identical on every
    call; the conv count reports new mutations only.
    """
    convs = make_circular_convs(vae)
    wrapped, required = make_wrapped_downsamplers(vae)
    return convs, wrapped, required


def _unwrapped_convs(*modules) -> int:
    import torch

    return sum(1 for module in modules for mod in module.modules()
               if isinstance(mod, torch.nn.Conv2d)
               and mod.padding_mode != "circular")


def _require_wrapped(pipe) -> None:
    """Fail closed unless every conv and required downsampler ends up wrapped."""
    make_circular_convs(pipe.unet)
    make_circular_convs(pipe.vae)
    wrapped, required = make_wrapped_downsamplers(pipe.vae)
    missing = _unwrapped_convs(pipe.unet, pipe.vae)
    if missing or required == 0 or wrapped != required:
        raise RuntimeError(
            f"{type(pipe).__name__}: circular patch incomplete "
            f"(unwrapped convs {missing}, downsamplers {wrapped}/{required})")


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
            pipeline = AutoPipelineForImg2Img.from_pretrained(
                self.ctx.key_dir(), variant="fp16",
                torch_dtype=torch.float16, use_safetensors=True, local_files_only=True)
            if hasattr(self.t2i, "set_progress_bar_config"):
                pipeline.set_progress_bar_config(disable=True)
            if self.seamless:
                _require_wrapped(pipeline)
            if torch.cuda.is_available() and self.ctx.has_cuda:
                if not self.ctx.low_vram:
                    pipeline.to("cuda")
                _apply_lowvram(pipeline, self.ctx.low_vram)
            # cache only a fully set up and verified pipeline, so a failed
            # attempt cannot leave an unverified object for the retry
            self.i2i = pipeline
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
