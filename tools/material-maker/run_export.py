#!/usr/bin/env python3
"""Run the patched Material Maker 1.8 CLI on a private Xvfb + lavapipe."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "tools" / "material-maker" / "work"
DEFAULT_GODOT = WORK / "godot" / "Godot_v4.7.2-stable_linux.x86_64"
DEFAULT_SOURCE = WORK / "material-maker"
SUFFIXES = ("_albedo.png", "_normal.png", "_rough.exr", "_displace.exr", "_occlusion.exr")


def ensure_display(display: str) -> None:
    socket = Path("/tmp/.X11-unix") / f"X{display.lstrip(':')}"
    if socket.exists():
        return
    subprocess.Popen(
        ["Xvfb", display, "-screen", "0", "1280x800x24", "-ac"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True,
    )
    for _ in range(40):
        if socket.exists():
            return
        time.sleep(0.1)
    raise RuntimeError(f"Xvfb {display} did not start")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--graph", action="append", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--godot", type=Path, default=DEFAULT_GODOT)
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--display", default=":97")
    parser.add_argument("--size", type=int, default=256)
    parser.add_argument("--target", default="Blender")
    parser.add_argument("--timeout", type=float, default=600.0)
    parser.add_argument("--expect", type=int, default=0, help="expected files per graph; 0 = at least one")
    args = parser.parse_args()

    if not args.godot.is_file():
        raise SystemExit(f"missing Godot: {args.godot}; run tools/material-maker/setup_linux.sh")
    if not (args.source / "project.godot").is_file():
        raise SystemExit(f"missing Material Maker source: {args.source}; run setup_linux.sh")

    ensure_display(args.display)
    args.out.mkdir(parents=True, exist_ok=True)
    state = WORK / "state"
    for name in ("data", "config", "cache", "state"):
        (state / name).mkdir(parents=True, exist_ok=True)

    command = [
        str(args.godot), "--path", str(args.source),
        "--display-driver", "x11", "--rendering-method", "forward_plus", "--rendering-driver", "vulkan",
        "--export-material", "--target", args.target, "--size", str(args.size),
        "-o", str(args.out.resolve()),
        *(str(graph.resolve()) for graph in args.graph),
    ]
    env = os.environ.copy()
    env.update({
        "DISPLAY": args.display,
        "VK_ICD_FILENAMES": "/usr/share/vulkan/icd.d/lvp_icd.json",
        "VK_DRIVER_FILES": "/usr/share/vulkan/icd.d/lvp_icd.json",
        "LIBGL_ALWAYS_SOFTWARE": "1",
        "XDG_DATA_HOME": str(state / "data"),
        "XDG_CONFIG_HOME": str(state / "config"),
        "XDG_CACHE_HOME": str(state / "cache"),
        "XDG_STATE_HOME": str(state / "state"),
    })
    log_path = args.out / "godot.log"
    with log_path.open("w", encoding="utf-8") as log:
        log.write("command: " + " ".join(command) + "\n")
        log.flush()
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=env,
                                   start_new_session=True)
        deadline = time.monotonic() + args.timeout
        stopped_after_done = False
        while process.poll() is None:
            if time.monotonic() > deadline:
                process.kill()
                process.wait()
                print(f"timed out after {args.timeout}s; see {log_path}", file=sys.stderr)
                return 124
            if log_path.is_file() and log_path.stat().st_size:
                tail = log_path.read_text(encoding="utf-8", errors="replace")[-4096:]
                if "\nDone" in tail or tail.startswith("Done"):
                    time.sleep(5.0)
                    if process.poll() is None:
                        process.terminate()
                        try:
                            process.wait(timeout=15.0)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait()
                        stopped_after_done = True
                    break
            time.sleep(1.0)
        code = process.returncode
        if stopped_after_done:
            code = 0

    failed = False
    for graph in args.graph:
        stem = graph.stem
        files = [args.out / f"{stem}{suffix}" for suffix in SUFFIXES]
        present = [path for path in files if path.is_file() and path.stat().st_size > 0]
        if args.expect and len(present) < args.expect:
            failed = True
        if not present:
            failed = True
        print(f"{stem}: {len(present)}/5 maps -> {args.out}")
        for path in files:
            if path.is_file():
                print(f"  {path.name} ({path.stat().st_size} bytes)")
    if code != 0:
        failed = True
        print(f"Godot exit {code}; see {log_path}", file=sys.stderr)
    elif failed:
        print(f"missing expected maps; see {log_path}", file=sys.stderr)
    else:
        print(f"clean exit 0; log {log_path}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
