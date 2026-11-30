#!/usr/bin/env python3
"""Derive 1024 backdrop alpha stencils from a raw generation pass.

The shipped 512 stencils carry the authored coverage and level per layer. This
one-off reads a raw 1024 anchor written by `forge generate --save-raw`, cuts a
two-level silhouette from that draw at the same coverage, and replaces the
stencil in place.
"""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

from forge.channels.albedo import derive_background_stencil


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw-dir", type=Path, required=True)
    parser.add_argument("--structure", type=Path, required=True)
    args = parser.parse_args()

    backgrounds = args.structure / "backgrounds"
    for stencil_path in sorted(backgrounds.glob("background_*_alpha.png")):
        stem = stencil_path.name.removesuffix("_alpha.png")
        raw_path = args.raw_dir / f"{stem}.png"
        if not raw_path.is_file():
            raise SystemExit(f"missing raw anchor {raw_path}")

        with Image.open(stencil_path) as old_image:
            old = np.asarray(old_image)
        level = int(old.max())
        coverage = float(old.mean() / level) if level else 0.0

        with Image.open(raw_path) as raw_image:
            field = np.asarray(raw_image.convert("L"))

        stencil = derive_background_stencil(field, coverage=coverage, level=level)
        Image.fromarray(stencil, "L").save(stencil_path)
        print(f"{stem}: coverage {coverage:.3f} -> "
              f"{np.count_nonzero(stencil) / stencil.size:.3f}, level {level}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
