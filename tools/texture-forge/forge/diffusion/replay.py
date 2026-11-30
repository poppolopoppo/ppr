"""Record and replay exact sampler calls without loading a GPU checkpoint."""

import hashlib
import json
import os
import platform
from importlib.metadata import PackageNotFoundError, version
from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory

import cv2
import numpy as np
import PIL

from .modes import CacheColdError
from ..catalogue import Catalogue
from ..paths import ForgePaths


def _sha(data) -> str:
    return hashlib.sha256(data).hexdigest()


def _json(data) -> bytes:
    return json.dumps(data, sort_keys=True, allow_nan=False).encode("utf-8")


def _write(path: Path, content: bytes) -> None:
    with TemporaryDirectory(prefix=".preview-", dir=path.parent) as scratch:
        fresh = Path(scratch) / path.name
        fresh.write_bytes(content)
        fresh.replace(path)


def recipe_hash(paths: ForgePaths, catalogue: Catalogue) -> str:
    package = Path(__file__).resolve().parents[2]
    inputs = {}
    for directory in ("forge", "pprlib"):
        inputs.update({f"code/{p.relative_to(package).as_posix()}": _sha(p.read_bytes())
                       for p in (package / directory).rglob("*.py")})
    inputs.update({f"authoring/{p.relative_to(paths.authoring_root).as_posix()}": _sha(p.read_bytes())
                   for p in paths.authoring_root.rglob("*") if p.is_file()})
    # Use the descriptor bytes the catalogue parsed, independent of selection.
    inputs.update({f"pack/{path.relative_to(paths.pack_root).as_posix()}": digest
                   for path, digest in catalogue.descriptor_hashes.items()})
    for relative in ("scripts/Generate-WorldgenAssets.py", "tools/texture-forge/reference_spec.json"):
        source = paths.repo_root / relative
        if source.is_file():
            inputs[relative] = _sha(source.read_bytes())
    return _sha(_json(inputs))


def environment(*, gpu: bool = False) -> dict:
    result = {
        "python": platform.python_version(), "system": platform.system(), "machine": platform.machine(),
        "numpy": np.__version__, "opencv": cv2.__version__, "pillow": PIL.__version__,
    }
    if gpu:
        import torch

        device = torch.cuda.current_device()
        result.update(torch=str(torch.__version__), cuda=torch.version.cuda, cudnn=torch.backends.cudnn.version(),
                      device=torch.cuda.get_device_name(device), capability=list(torch.cuda.get_device_capability(device)),
                      deterministic=torch.are_deterministic_algorithms_enabled(),
                      cublas_workspace=os.environ.get("CUBLAS_WORKSPACE_CONFIG"))
        for dependency in ("diffusers", "transformers", "accelerate", "safetensors"):
            try:
                result[dependency] = version(dependency)
            except PackageNotFoundError:
                result[dependency] = None
    return result


class RunSampler:
    """Bind RGB samples to the complete producer identity and sampler arguments."""

    def __init__(self, backend, *, seed: int, recipe: str, model: dict, environment: dict,
                 directory: Path | None = None):
        self.backend = backend
        self.directory = directory
        self.identity = {"schema_version": 1, "seed": seed, "recipe": recipe,
                         "model": model, "environment": environment}
        self.asset = ""
        self.calls = []
        if backend is not None and directory is not None:
            directory.mkdir(parents=True, exist_ok=True)
            _write(directory / "run.json", _json(self.identity))

    @classmethod
    def replay(cls, directory: Path, *, seed: int, recipe: str, profile: dict):
        path = directory / "run.json"
        try:
            record = json.loads(path.read_bytes())
        except FileNotFoundError as error:
            raise CacheColdError(f"{path}: missing preview run record") from error
        if (not isinstance(record, dict) or record.get("schema_version") != 1
                or not isinstance(record.get("model"), dict)
                or not isinstance(record.get("environment"), dict) or not record["environment"]):
            raise ValueError(f"{path}: invalid preview run record")
        for key, expected in (("seed", seed), ("recipe", recipe)):
            if record.get(key) != expected:
                raise CacheColdError(f"{path}: preview {key} does not match the requested run")
        model = record["model"]
        if any(model.get(key) != expected for key, expected in profile.items()):
            raise CacheColdError(f"{path}: preview model does not match the requested checkpoint")
        return cls(None, seed=seed, recipe=recipe, model=model, environment=record["environment"], directory=directory)

    def _sample(self, operation, prompts, size, seeds, steps, guidance, negative, *, init=None, strength=None):
        request = {"operation": operation, "prompts": list(prompts), "seeds": list(seeds), "size": size,
                   "steps": steps, "guidance": guidance, "negative": negative}
        if init is not None:
            request.update(init_sha256=_sha(np.ascontiguousarray(init, dtype="<f4").tobytes()), strength=strength)
        key = _sha(_json({"run": self.identity, "sample": request}))
        if self.directory is not None:
            file = self.directory / f"{key}.npy"
            receipt = file.with_suffix(".json")

        if self.backend is None:
            try:
                content = file.read_bytes()
                signature = json.loads(receipt.read_bytes())
            except FileNotFoundError as error:
                raise CacheColdError(f"{self.asset}: missing preview for {operation} {seeds} ({file})") from error
            if signature != {"key": key, "sha256": _sha(content)}:
                raise CacheColdError(f"{file}: stale preview sample")
            result = np.load(BytesIO(content), allow_pickle=False)
        else:
            if init is None:
                result = self.backend.txt2img(prompts, size, seeds, steps, guidance, negative)
            else:
                result = self.backend.img2img(prompts, init, size, seeds, steps, guidance, strength, negative)
            if self.directory is not None:
                stream = BytesIO()
                np.save(stream, result, allow_pickle=False)
                content = stream.getvalue()
                _write(file, content)
                _write(receipt, _json({"key": key, "sha256": _sha(content)}))

        if result.shape != (len(seeds), size, size, 3) or result.dtype != np.float32:
            raise ValueError(f"{operation}: invalid sampler output shape or format")
        self.calls.append({"asset": self.asset, "operation": operation, "seeds": list(seeds),
                           "steps": steps, "guidance": guidance, "key": key})
        return result

    def txt2img(self, prompts, size, seeds, steps, guidance, negative):
        return self._sample("txt2img", prompts, size, seeds, steps, guidance, negative)

    def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
        return self._sample("img2img", prompts, size, seeds, steps, guidance, negative, init=init, strength=strength)
