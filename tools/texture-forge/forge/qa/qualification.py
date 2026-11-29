"""Trial limits for native qualification metrics; independent of publication gates."""

import math

_SPATIAL_LIMITS = {"colour": 0.020, "surface": 0.040}


def _exceeds(value, limit):
    return type(value) not in (int, float) or not (0 <= value <= limit and math.isfinite(value))


def _seam_limit(role, extent):
    if role == "normal":
        return 8 if extent < 16 else 2 if extent < 64 else 1
    return 0.03 if extent < 16 else 0.010 if extent < 64 else 0.005


def _check_level(level, role):
    if level.get("metrics_version") != 2:
        raise ValueError("expected metrics_version 2")

    sizes = {"x": level["width"], "y": level["height"]}
    lods = [0] if sizes == {"x": 1, "y": 1} else [0, 0.25, 0.5, 0.75]
    trial = level["qualification"]
    seams = trial["seam_excess"]
    spatial = trial["absolute_spatial_error"]
    if [row["lod"] for row in seams] != lods or [row["lod"] for row in spatial] != lods:
        raise ValueError("invalid qualification LOD inventory")

    violations = []
    for row in seams:
        for axis, extent in sizes.items():
            metric = "seam" if extent < 16 else "excess"
            limit = _seam_limit(role, extent)
            values = row[axis][metric]
            if len(values) != (1 if role == "normal" else 4):
                raise ValueError("invalid seam channel inventory")
            for channel, value in enumerate(values):
                if _exceeds(value, limit):
                    label = "seam" if metric == "seam" else "seam_excess"
                    violations.append(f"{row['lod']:g}/{axis}/{channel}: {label} {value} exceeds {limit}")

    if role in _SPATIAL_LIMITS:
        limit = _SPATIAL_LIMITS[role]
        for row in spatial:
            if len(row["channels"]) != 4:
                raise ValueError("invalid spatial channel inventory")
            for channel, stats in enumerate(row["channels"]):
                value = stats["p99"]
                if _exceeds(value, limit):
                    violations.append(f"{row['lod']:g}/{channel}: absolute_spatial_error p99 {value} exceeds {limit}")

    if role == "surface" and trial.get("neutral_alpha_exact") is not True:
        violations.append("neutral_alpha_exact is false")
    return violations


def check_qualification(report):
    """Return located trial failures without changing the publication report."""
    violations = []
    if not report.get("assets"):
        return ["no measured qualification assets"]
    for key, asset in report["assets"].items():
        levels = asset.get("levels")
        if not levels:
            violations.append(f"{key}: no measured qualification levels")
            continue
        for level in levels:
            location = f"{key}/{level.get('width')}x{level.get('height')}"
            try:
                violations.extend(f"{location}/{message}" for message in _check_level(level, asset["role"]))
            except (KeyError, TypeError, ValueError) as error:
                violations.append(f"{location}: invalid or missing qualification metrics ({error})")
    return violations
