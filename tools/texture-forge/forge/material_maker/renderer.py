"""Pinned Linux Material Maker launcher."""

import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path


_COMMIT = "7d6daae3c74c09720afe4138ce09699ab3591ce1"
_GODOT = "8d106cbe6144c2dc7e881d61d2429c1a8a76e6b22ef48bd5e48dcf934953f71e"
_PATCH = "25562f8d8ef9b4951dccb64fead8a0d2ed0585d212ae1692b34f01c05e11d73f"
_SCRIPTS = {
    "parse_args.gd": "d81da7bf193c911d8a34cb0a4c64330f3b5897b3d1e9439fa20defb69318df93",
    "addons/material_maker/engine/multi_renderer.gd": "d45e5478021ec468dc65f372da00737b74ca961cab1de339c661cda323c4854c",
}


def _configured(name):
    value = os.environ.get(name)
    if not value:
        raise ValueError(f"set {name} to the pinned Material Maker toolchain path")
    return Path(value).resolve(strict=True)


def _digest(path):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _capture(project, *arguments):
    try:
        return subprocess.check_output(
            ["git", "-C", str(project), *arguments], text=True, timeout=30
        ).strip()
    except subprocess.SubprocessError as error:
        raise RuntimeError(f"cannot verify Material Maker checkout at {project}") from error


def render_graphs(graphs, destination, size):
    godot = _configured("FORGE_MATERIAL_MAKER_GODOT")
    project = _configured("FORGE_MATERIAL_MAKER_PROJECT")
    if _digest(godot) != _GODOT:
        raise ValueError("Godot executable differs from the pinned 4.7.2 release")
    commit = _capture(project, "rev-parse", "HEAD")
    actual_changes = set(_capture(project, "diff", "--name-only", "HEAD").splitlines())
    if commit != _COMMIT or actual_changes != _SCRIPTS.keys():
        raise ValueError("Material Maker project must be the pinned checkout with only the Forge CLI patch")
    for relative, expected in _SCRIPTS.items():
        if _digest(project / relative) != expected:
            raise ValueError(f"{relative}: Material Maker CLI patch differs from the pin")

    tools = {}
    for tool in ("xvfb-run", "timeout"):
        tools[tool] = shutil.which(tool)
        if tools[tool] is None:
            raise ValueError(f"Material Maker export requires {tool} on PATH")
    driver = Path(os.environ.get("FORGE_MATERIAL_MAKER_VULKAN_ICD",
                                 "/usr/share/vulkan/icd.d/lvp_icd.json")).resolve(strict=True)
    identity = {
        "project_commit": commit,
        "tool_hashes": {"godot": _GODOT, "cli_patch": _PATCH, "vulkan_icd": _digest(driver), **_SCRIPTS},
        "rendering": {"method": "forward_plus", "driver": "vulkan", "target": "Blender", "size": size},
        "invocations": {},
    }

    for graph_id, graph in sorted(graphs.items()):
        raw = destination / graph_id
        raw.mkdir()
        env = os.environ.copy()
        for name in ("DATA", "CONFIG", "CACHE", "STATE"):
            state = raw / f"xdg-{name.lower()}"
            state.mkdir()
            env[f"XDG_{name}_HOME"] = str(state)
        env.update(VK_DRIVER_FILES=str(driver), VK_ICD_FILENAMES=str(driver), LIBGL_ALWAYS_SOFTWARE="1")
        command = [
            tools["xvfb-run"], "-a", tools["timeout"], "--kill-after=10", "180", str(godot),
            "--path", str(project), "--display-driver", "x11", "--rendering-method", "forward_plus",
            "--rendering-driver", "vulkan", "--export-material", "--target", "Blender",
            "--size", str(size), "-o", str(raw), str(graph),
        ]
        (raw / "command.json").write_text(json.dumps(command, indent=2) + "\n", encoding="utf-8")
        log_path = raw / "godot.log"
        with log_path.open("wb") as log:
            result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, check=False)
        if result.returncode:
            tail = "\n".join(log_path.read_text(errors="replace").splitlines()[-12:])
            raise RuntimeError(f"Material Maker graph {graph_id} exited {result.returncode}:\n{tail}")
        if not any(path.is_file() for path in raw.glob(f"{graph.stem}_albedo.*")):
            raise ValueError(f"Material Maker graph {graph_id} did not export an albedo")
        identity["invocations"][graph_id] = {"command": command, "log_sha256": _digest(log_path)}
    return identity
