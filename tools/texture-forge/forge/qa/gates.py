"""Evaluate the Texture Forge inventory and numeric quality gates."""

import math

THRESHOLDS = {
    "colour": {"mean_error": 0.02, "bilinear_edge_p99": 0.03, "trilinear_edge_p99": 0.03},
    "surface": {"mean_error": 0.02, "bilinear_edge_p99": 0.03, "trilinear_edge_p99": 0.03,
                "roughness_p99": 0.05, "tail_green_error": 2 / 255},
    "normal": {"mean_error": 0.02, "bilinear_edge_p99": 8, "trilinear_edge_p99": 8,
               "angular_rms": 3, "angular_p99": 8},
}


def _within(value, limit):
    return type(value) in (float, int) and 0 <= value <= limit and math.isfinite(value)


def check(report: dict, *, thresholds: dict) -> list[str]:
    """Return the distinct violated gate names; absent or invalid measurements fail."""
    failed = set(report.get("errors", {}))
    assets = report.get("assets")
    if not isinstance(assets, dict) or not assets:
        if not failed:
            failed.add("inventory")
        return sorted(failed)

    limits = {role: defaults | thresholds.get(role, {}) for role, defaults in THRESHOLDS.items()}
    for asset in assets.values():
        if not isinstance(asset, dict):
            failed.add("inventory")
            continue
        if asset.get("errors"):
            failed.update(asset["errors"])
            continue
        role = asset.get("role")
        if not isinstance(role, str) or role not in limits:
            failed.add("role")
            continue
        levels = asset.get("levels")
        if not isinstance(levels, list) or not levels or len(levels) != asset.get("level_count"):
            failed.add("measurement")
            continue
        for index, level in enumerate(levels):
            if not isinstance(level, dict):
                failed.add("measurement")
                continue
            for metric, limit in limits[role].items():
                if metric == "tail_green_error" and index != len(levels) - 1:
                    continue
                value = level.get(metric)
                if metric == "mean_error":
                    channels = 3 if role == "normal" else 4
                    passed = (isinstance(value, list) and len(value) == channels
                              and all(_within(channel, limit) for channel in value))
                else:
                    passed = _within(value, limit)
                if not passed:
                    failed.add(metric)
            if role == "normal" and level.get("flat_exact") is not True:
                failed.add("flat_exact")

    return sorted(failed)
