#!/usr/bin/env python3
"""Run Material Maker 1.8 export with a file watchdog and retries."""

from __future__ import annotations

import argparse
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

MM = Path("/home/bek/Apps/material_maker_1_8_linux/material_maker.x86_64")
SUFFIXES = ("_albedo.png", "_normal.png", "_rough.exr", "_displace.exr", "_occlusion.exr")


def complete(out: Path, stem: str) -> bool:
    return all((out / f"{stem}{suffix}").is_file() and (out / f"{stem}{suffix}").stat().st_size > 0
               for suffix in SUFFIXES)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("graph", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--size", type=int, default=256)
    parser.add_argument("--attempts", type=int, default=12)
    parser.add_argument("--attempt-timeout", type=float, default=120.0)
    parser.add_argument("--grace", type=float, default=1.0)
    args = parser.parse_args()

    stem = args.graph.stem
    args.out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["DISPLAY"] = env.get("DISPLAY", ":0")
    log = args.out / "export.log"
    for attempt in range(1, args.attempts + 1):
        command = [
            str(MM), "--audio-driver", "Dummy", "--export-material", "--target", "Blender",
            "--size", str(args.size), "-o", str(args.out.resolve()), str(args.graph.resolve()),
        ]
        with log.open("ab") as stream:
            stream.write(f"\n===== attempt {attempt} =====\n".encode())
            stream.flush()
            process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT, env=env,
                                       start_new_session=True)
        started = time.monotonic()
        status = None
        while time.monotonic() - started < args.attempt_timeout:
            if complete(args.out, stem):
                status = "complete"
                break
            code = process.poll()
            if code is not None:
                status = f"exit {code}"
                break
            time.sleep(0.25)
        if status == "complete":
            # The exporter often hangs after writing the files.
            time.sleep(args.grace)
            try:
                os.killpg(process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            print(f"{stem}: complete on attempt {attempt}")
            return 0
        if process.poll() is None:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        process.wait()
        print(f"{stem}: attempt {attempt} {status}")
        time.sleep(0.5)
    print(f"{stem}: failed after {args.attempts} attempts", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
