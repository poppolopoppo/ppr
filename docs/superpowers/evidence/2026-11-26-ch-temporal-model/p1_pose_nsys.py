#!/usr/bin/env python3
"""Nsight launch adapter for the archived Linux clang-rel ELF and pose only."""
import hashlib
import os
from pathlib import Path
import shutil
import sys

args = sys.argv[1:]
if args[:1] == ["launch"]:
    i = next(i for i, arg in enumerate(args) if Path(arg).name == "app.game")
    # The bloom startup-value location in the debugger fixture is ELF-specific.
    expected = "56f187651e3fe3b56f97de32f9f7de0bf79c3a5c280aa84b830ace32da0491ff"
    if hashlib.sha256(Path(args[i]).read_bytes()).hexdigest() != expected:
        sys.exit("Executable mismatch: re-establish the pose using this build's debugger symbols.")
    args[args.index("--trace=vulkan,osrt")] = "--trace=vulkan,vulkan-annotations,osrt"
    args[i:i] = [shutil.which("gdb"), "-q", "-nx", "-batch", "--return-child-result",
                 "-x", str(Path(__file__).with_name("p1_pose.gdb")), "--args"]

nsys = os.environ["P1_NSYS"]
os.execv(nsys, [nsys, *args])
