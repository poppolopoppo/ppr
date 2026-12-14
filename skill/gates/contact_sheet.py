#!/usr/bin/env python3
"""Render a sphere + plane preview under three lights from the material maps."""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np

from common import load_rgb, load_scalar, render_contact_sheet


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--albedo", type=Path, required=True)
    parser.add_argument("--normal", type=Path, required=True)
    parser.add_argument("--roughness", type=Path)
    parser.add_argument("--height", type=Path)
    parser.add_argument("--ao", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--size", type=int, default=256)
    args = parser.parse_args()

    albedo = load_rgb(args.albedo)
    normal = load_rgb(args.normal)
    if albedo is None or normal is None:
        raise SystemExit("albedo and normal are required and must be readable")
    shape = albedo.shape[:2]
    roughness = load_scalar(args.roughness) if args.roughness else np.full(shape, 0.7, np.float32)
    ao = load_scalar(args.ao) if args.ao else np.ones(shape, np.float32)
    if roughness is None:
        roughness = np.full(shape, 0.7, np.float32)
    if ao is None:
        ao = np.ones(shape, np.float32)
    render_contact_sheet(albedo, normal, roughness, ao, args.output, size=args.size)
    print(f"wrote {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
