"""pprdif — diffusion-based rebuild of the PPR tileset pipeline.

Layout (per docs/design-diffusion-rebuild.md):
    models.py    single SD-model context (fp16, CPU offload, slicing)
    sampler.py   seamless circular-pad sampling, txt2img + img2img
    prompting.py deterministic per-material prompts from reference_spec.json
    channels.py  deterministic cv2/np derivation of the 10-channel contract
    tiles.py     autotile cutting on top of pprlib.autotile masks (contract kept)
    bombsite.py  pprlib.bombing-style composites from diffusion variants
    stage_b.py   torch-free worker functions for the ProcessPoolExecutor stage
    schedule.py  two-stage concurrent executor (GPU stage A / CPU stage B)

`channels`, `tiles`, `bombsite` and `stage_b` never import torch: the CPU
stage runs in worker processes that must stay torch-free.
"""
