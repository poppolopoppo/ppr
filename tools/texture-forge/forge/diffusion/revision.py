"""Identity that decides whether a cached diffusion preview is reusable.

Every preview path composes one revision from the pinned model fingerprint and
the method that produced the pixels. Cached mode never loads the checkpoint, so
the model identity has to be baked into the filename rather than read from a
live pipeline.
"""

import hashlib

from .models import ModelContext, _WEIGHT_HASHES


def _model_revision() -> str:
    fingerprint = hashlib.sha256()
    for relative, digest in sorted(_WEIGHT_HASHES.items()):
        fingerprint.update(f"{relative}\0{digest}\n".encode("ascii"))
    return f"{ModelContext.key}@{fingerprint.hexdigest()[:12]}"


MODEL_REVISION = _model_revision()


def cache_revision(method: str, version: int) -> str:
    """Compose the pinned model identity with a method name and revision.

    `version` is the cache's method revision: bump it beside the method when its
    sampler, pipeline, or composed result changes, even when its inputs do not.
    """
    if not method or int(version) < 0:
        raise ValueError(f"invalid cache revision {method!r} v{version!r}")
    return f"{MODEL_REVISION}-{method}-v{int(version)}"
