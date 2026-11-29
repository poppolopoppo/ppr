#!/usr/bin/env python3
"""Standalone regression runner (no pytest required).

Usage:
    python3 tests/run_tests.py            # run all tests/test_*.py
    python3 tests/run_tests.py channels   # only files matching *channels*

Each file may define plain ``test_*`` functions. They are imported with the
repository root on sys.path, called in definition order, and reported with a
traceback on failure. Exit code is 0 only when every test passes.
"""
from __future__ import annotations

import importlib.util
import pathlib
import sys
import time
import traceback

ROOT = pathlib.Path(__file__).resolve().parents[1]
TESTS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))


def load_module(path: pathlib.Path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)  # type: ignore[union-attr]
    return mod


def main(argv: list[str]) -> int:
    needle = argv[1] if len(argv) > 1 else ""
    files = sorted(TESTS.glob("test_*.py"))
    if needle:
        files = [f for f in files if needle in f.name]
    if not files:
        print(f"no test files matched {needle!r}")
        return 2

    passed = failed = 0
    started = time.time()
    for path in files:
        print(f"\n{path.name}")
        try:
            mod = load_module(path)
        except Exception:
            failed += 1
            print("  LOAD FAILED")
            traceback.print_exc()
            continue
        names = [n for n in dir(mod) if n.startswith("test_") and callable(getattr(mod, n))]
        for name in names:
            try:
                getattr(mod, name)()
            except Exception:
                failed += 1
                print(f"  FAIL {name}")
                traceback.print_exc()
            else:
                passed += 1
                print(f"  ok   {name}")

    total = passed + failed
    print(f"\n{passed}/{total} tests passed in {time.time() - started:.2f}s")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
