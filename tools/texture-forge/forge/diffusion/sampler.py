"""pprdif.sampler
================
Seamless sampling on top of the loaded model context.

Seamlessness: every nn.Conv2d in the U-Net and VAE forward path is switched
to padding_mode='circular'. PyTorch applies that mode during forward
(`torch/nn/modules/conv.py`), so the attribute can simply be set. Two things
still need explicit handling in the VAE:

* `Downsample2D` pads right/bottom with constant zeros *before* its stride-2
  convolution (`diffusers/models/downsampling.py`), so it needs a reborn
  conv that pads symmetrically and circularly instead.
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


def make_wrapped_downsamplers(module) -> int:
    """Replace VAE zero-padded stride-2 downsamplers with wrapped ones.

    `Downsample2D` with `padding == 0` appends a constant-zero row and column
    before a padding-free convolution, which injects a hard border for any
    size. Rebuilding its conv with padding 1 and circular padding keeps the
    same output extent while reading the wrapped neighbours instead.
    """
    import torch

    count = 0
    for mod in module.modules():
        if type(mod).__name__ != "Downsample2D":
            continue
        if not getattr(mod, "use_conv", False) or mod.padding != 0:
            continue
        conv = mod.conv
        wrapped = torch.nn.Conv2d(
            conv.in_channels, conv.out_channels, conv.kernel_size,
            conv.stride, 1, conv.dilation, conv.groups,
            conv.bias is not None, padding_mode="circular")
        wrapped.weight.data.copy_(conv.weight.data)
        if conv.bias is not None:
            wrapped.bias.data.copy_(conv.bias.data)
        wrapped.to(conv.weight.device, conv.weight.dtype)
        mod.conv = wrapped
        if hasattr(mod, "Conv2d_0"):
            mod.Conv2d_0 = wrapped
        mod.padding = 1
        count += 1
    return count


def make_circular_vae(vae) -> tuple[int, int]:
    """Circularise a VAE: convs plus its wrapped stride-2 downsamplers."""
    return make_circular_convs(vae), make_wrapped_downsamplers(vae)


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
            n = make_circular_convs(self.t2i.unet)
            m, d = make_circular_vae(self.t2i.vae)
            if not n or not m or not d:
                raise RuntimeError("U-Net or VAE boundary not wrapped")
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
                make_circular_convs(self.i2i.unet)
                make_circular_vae(self.i2i.vae)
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
