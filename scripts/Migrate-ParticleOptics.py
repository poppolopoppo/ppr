"""One-shot particle-optics migration for the shipped worldgen pack.

Every particle must behave as a translucent absorbing medium in the world
lighting tracer. Liquid particles already author that form. This tool derives a
neutral extinction coefficient for the solid particle forms from the authored
tint alpha and the stylized albedo texture, once, and writes it as content:

* a particle-representation material with an opaque transport becomes
  ``alpha_mode = "blend"`` with a capped tint alpha and an absorbing transport;
* a diggable terrain material with an opaque transport keeps its opaque terrain
  appearance and gains ``[appearance.particle_optics]``, the form it uses only
  when it is instantiated as a particle.

The mapping is an art rule, not measured optics. For a fully covered pixel it
transmits 77-92% per nominal 1/3 m cell, darker albedo extinguishing slightly
more. A pile still attenuates multiplicatively; zero coverage transmits fully.

Python 3.11+, standard library only. Dry-run by default; pass ``--write`` to
apply. A second dry run after ``--write`` produces no diff.

Usage:
    python scripts/Migrate-ParticleOptics.py [--root assets/worldgen/default] [--write]
"""

from __future__ import annotations

import argparse
import difflib
import math
import re
import struct
import sys
import tomllib
import zlib
from pathlib import Path

PACK_ROOT = Path(__file__).resolve().parents[1] / "assets/worldgen/default"

# Art constants, documented in the migration plan.
CAP_ALPHA_BYTE = 192
NOMINAL_CELL_M = 1.0 / 3.0


def srgb_to_linear(byte: int) -> float:
    value = byte / 255.0
    return value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4


LINEAR = [srgb_to_linear(value) for value in range(256)]


def read_png_rgba(path: Path) -> tuple[int, int, int, bytearray]:
    """Decode an 8-bit, noninterlaced RGB/RGBA PNG into unfiltered rows."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")

    offset = 8
    header = None
    compressed = bytearray()
    while offset < len(data):
        length = struct.unpack(">I", data[offset : offset + 4])[0]
        kind = data[offset + 4 : offset + 8]
        chunk = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            compressed += chunk
        elif kind == b"IEND":
            break

    if header is None:
        raise ValueError(f"{path}: missing IHDR")
    width, height, depth, colour, compression, filter_method, interlace = header
    if depth != 8 or colour not in (2, 6) or compression != 0 or filter_method != 0 or interlace != 0:
        raise ValueError(
            f"{path}: unsupported PNG (depth {depth}, colour {colour}, interlace {interlace}); "
            "the migration expects 8-bit noninterlaced RGB/RGBA"
        )

    bytes_per_pixel = 3 if colour == 2 else 4
    stride = width * bytes_per_pixel
    raw = zlib.decompress(compressed)
    expected = (stride + 1) * height
    if len(raw) != expected:
        raise ValueError(f"{path}: decompressed size {len(raw)} != {expected}")

    rows = bytearray(stride * height)
    previous = bytearray(stride)
    position = 0
    for row in range(height):
        kind = raw[position]
        position += 1
        line = bytearray(raw[position : position + stride])
        position += stride
        if kind == 1:
            for index in range(bytes_per_pixel, stride):
                line[index] = (line[index] + line[index - bytes_per_pixel]) & 0xFF
        elif kind == 2:
            for index in range(stride):
                line[index] = (line[index] + previous[index]) & 0xFF
        elif kind == 3:
            for index in range(stride):
                left = line[index - bytes_per_pixel] if index >= bytes_per_pixel else 0
                line[index] = (line[index] + ((left + previous[index]) >> 1)) & 0xFF
        elif kind == 4:
            for index in range(stride):
                left = line[index - bytes_per_pixel] if index >= bytes_per_pixel else 0
                up = previous[index]
                up_left = previous[index - bytes_per_pixel] if index >= bytes_per_pixel else 0
                estimate = left + up - up_left
                distance_left = abs(estimate - left)
                distance_up = abs(estimate - up)
                distance_up_left = abs(estimate - up_left)
                if distance_left <= distance_up and distance_left <= distance_up_left:
                    predictor = left
                elif distance_up <= distance_up_left:
                    predictor = up
                else:
                    predictor = up_left
                line[index] = (line[index] + predictor) & 0xFF
        elif kind != 0:
            raise ValueError(f"{path}: unsupported filter {kind}")

        rows[row * stride : (row + 1) * stride] = line
        previous = line

    return width, height, bytes_per_pixel, rows


def texture_statistics(path: Path) -> tuple[float, float]:
    """Return (alpha-weighted linear Rec.709 luminance, mean alpha)."""
    width, height, bytes_per_pixel, rows = read_png_rgba(path)
    stride = width * bytes_per_pixel
    alpha_sum = 0.0
    weighted_luminance = 0.0
    count = width * height
    for row in range(height):
        base = row * stride
        for column in range(width):
            index = base + column * bytes_per_pixel
            alpha = rows[index + 3] if bytes_per_pixel == 4 else 255
            if alpha == 0:
                continue
            weight = alpha / 255.0
            luminance = (
                0.2126 * LINEAR[rows[index]]
                + 0.7152 * LINEAR[rows[index + 1]]
                + 0.0722 * LINEAR[rows[index + 2]]
            )
            alpha_sum += weight
            weighted_luminance += weight * luminance

    mean_alpha = alpha_sum / count
    mean_luminance = weighted_luminance / alpha_sum if alpha_sum > 0.0 else 0.0
    return mean_luminance, mean_alpha


def particle_optics(alpha_byte: int, luminance: float, mean_alpha: float) -> tuple[float, float]:
    """Return (substituted tint opacity, per-metre extinction)."""
    tint = min(alpha_byte / 255.0, CAP_ALPHA_BYTE / 255.0)
    coverage = tint * mean_alpha * (0.10 + 0.20 * (1.0 - min(max(luminance, 0.0), 1.0)))
    transmission = 1.0 - coverage
    if not 0.0 < transmission <= 1.0:
        raise ValueError(f"transmission {transmission} outside (0,1]")
    return tint, -math.log(transmission) / NOMINAL_CELL_M


def pack_texture_source(root: Path, asset_name: str) -> Path:
    pack = tomllib.loads((root / "pack.toml").read_text())
    entry = pack["assets"].get(asset_name)
    if entry is None:
        raise ValueError(f"{root.name}: albedo texture asset {asset_name!r} is not declared in pack.toml")
    descriptor = tomllib.loads((root / entry["descriptor"]).read_text())
    return root / descriptor["source"]


def section_bounds(lines: list[str], header: str) -> tuple[int, int]:
    pattern = re.compile(rf"^{re.escape(header)}\s*$")
    starts = [index for index, line in enumerate(lines) if pattern.match(line.strip())]
    if len(starts) != 1:
        raise ValueError(f"expected exactly one {header} section, found {len(starts)}")
    start = starts[0]
    end = len(lines)
    for index in range(start + 1, len(lines)):
        if lines[index].lstrip().startswith("["):
            end = index
            break
    return start, end


def set_section_values(lines: list[str], header: str, values: dict[str, str]) -> None:
    start, end = section_bounds(lines, header)
    pending = dict(values)
    for index in range(start + 1, end):
        for key in list(pending):
            match = re.match(rf"^(\s*){re.escape(key)}\s*=\s*.*$", lines[index])
            if match:
                lines[index] = f"{match.group(1)}{key} = {pending.pop(key)}\n"
                break
    if pending:
        raise ValueError(f"{header}: missing keys {sorted(pending)}")


def append_section(lines: list[str], header: str, values: dict[str, str]) -> None:
    while lines and lines[-1].strip() == "":
        lines.pop()
    lines.append("\n")
    lines.append(f"{header}\n")
    for key, value in values.items():
        lines.append(f"{key} = {value}\n")


# ------------------------------------------------------------------
# P3 density retune cohorts
# ------------------------------------------------------------------
# Explicit membership, not inferred from names at runtime. L is the lab/fixture
# and light-mineral cohort, M the soils/porous/ordinary rock cohort, H the
# ore/metal/crystal cohort. The six base particle-form solids are retuned with
# the same rule so they cannot stay stale. Authored liquids, vacuum gases, glass
# and ice are not members.
_L = {key for key in """
algae aluminum anhydrite autunite azurite basalt breccia calcite chalk clay coal
conglomerate copper copper_ore dirt dolomite emerald fluorite gneiss granite
gypsum iron iron_ore lab_emitter lab_green lab_hot_metal lab_pbr_0 lab_pbr_1
lab_pbr_2 lab_pbr_3 lab_red lab_wall laterite limestone obsidian phosphorite
pumice ruby rust salt sandstone shale showcase_amber_lamp showcase_cyan_insert
showcase_housing showcase_pipe_horizontal showcase_pipe_vertical showcase_tread
showcase_violet_sculpture slime sulfur tuff uranium_ore wolframite
""".split()}
COHORT = {key: "L" for key in _L if key.startswith(("lab_", "showcase_"))}
COHORT.update({key: "L" for key in ("salt", "gypsum", "anhydrite", "aluminum", "sulfur")})
COHORT.update(
    {
        key: "M"
        for key in (
            "algae", "basalt", "breccia", "calcite", "chalk", "clay", "coal", "conglomerate", "copper",
            "dirt", "dolomite", "gneiss", "granite", "iron", "laterite", "limestone", "obsidian", "pumice",
            "rust", "sandstone", "shale", "slime", "tuff", "wolframite",
        )
    }
)
COHORT.update(
    {
        key: "H"
        for key in ("autunite", "azurite", "copper_ore", "emerald", "fluorite", "iron_ore", "phosphorite",
                    "ruby", "uranium_ore")
    }
)
COHORT.update({"ash": "M", "pebbles": "M", "regolith": "M", "sand": "M", "snow": "L", "lab_clay": "L"})
SINKS = {"bedrock", "masonry"}
TIER = {"L": 1.30, "M": 1.50, "H": 1.65}
RETUNE = set(COHORT) | SINKS
SINK_SIGMA_PER_M = 64.0


def format_sigmas(sigmas: tuple[float, float, float]) -> dict[str, str]:
    return {
        "sigma_r_per_m": f"{sigmas[0]:.6f}",
        "sigma_g_per_m": f"{sigmas[1]:.6f}",
        "sigma_b_per_m": f"{sigmas[2]:.6f}",
    }


def retune(root: Path, write: bool) -> int:
    """Apply the P3 relative opacity uplift to the explicit retune cohort."""
    changed = 0
    for path in sorted(root.glob("materials/asset-material_*.toml")):
        key = path.stem.removeprefix("asset-material_")
        if key not in RETUNE:
            continue

        text = path.read_text()
        document = tomllib.loads(text)
        appearance = document.get("appearance", {})
        transport = appearance.get("transport", {})
        representation = document.get("representation")
        rgba = appearance["color_rgba"]
        red, green, blue, alpha = (int(rgba[index : index + 2], 16) for index in range(0, 8, 2))
        albedo = appearance.get("albedo_texture")
        if albedo:
            luminance, mean_alpha = texture_statistics(pack_texture_source(root, albedo))
        else:
            luminance = 0.2126 * LINEAR[red] + 0.7152 * LINEAR[green] + 0.0722 * LINEAR[blue]
            mean_alpha = 1.0

        tint, base_sigma = particle_optics(alpha, luminance, mean_alpha)
        if key in SINKS:
            new_sigma = SINK_SIGMA_PER_M
            cohort = "sink"
            multiplier = 0.0
        else:
            cohort = COHORT[key]
            multiplier = TIER[cohort]
            opacity = -multiplier * math.expm1(-base_sigma * NOMINAL_CELL_M)
            if not 0.0 <= opacity < 1.0:
                raise ValueError(f"{key}: retuned opacity {opacity} outside [0,1)")
            new_sigma = -math.log1p(-opacity) / NOMINAL_CELL_M
        sigmas = (new_sigma, new_sigma, new_sigma)
        lines = text.splitlines(keepends=True)

        old_sigma = 0.0
        if "particle_optics" in appearance:
            old_sigma = appearance["particle_optics"]["sigma_r_per_m"]
        elif transport:
            old_sigma = transport.get("sigma_r_per_m", 0.0)

        if key in SINKS or representation == "particle":
            updates = {"model": '"absorbing"', **format_sigmas(sigmas)}
            set_section_values(lines, "[appearance.transport]", updates)
            if representation == "particle":
                set_section_values(
                    lines, "[appearance]", {"alpha_mode": '"blend"', "color_rgba": f'"{red:02X}{green:02X}{blue:02X}{min(alpha, CAP_ALPHA_BYTE):02X}"'}
                )
        else:
            values = {"opacity": f"{tint:.6f}", **format_sigmas(sigmas)}
            if any(line.strip() == "[appearance.particle_optics]" for line in lines):
                set_section_values(lines, "[appearance.particle_optics]", values)
            else:
                append_section(lines, "[appearance.particle_optics]", values)

        updated = "".join(lines)
        parsed = tomllib.loads(updated)
        new_appearance = parsed["appearance"]
        if key in SINKS or representation == "particle":
            assert new_appearance["transport"]["model"] == "absorbing"
            assert new_appearance["transport"]["sigma_r_per_m"] == float(f"{new_sigma:.6f}")
        else:
            assert new_appearance["particle_optics"]["sigma_r_per_m"] == float(f"{new_sigma:.6f}")

        base_p = -math.expm1(-base_sigma * NOMINAL_CELL_M)
        old_p = -math.expm1(-old_sigma * NOMINAL_CELL_M)
        new_p = -math.expm1(-new_sigma * NOMINAL_CELL_M)
        print(
            f"{key:28s} cohort={cohort:4s} m={multiplier:.2f} "
            f"authored_p={base_p:.6f} p={old_p:.6f}->{new_p:.6f} "
            f"T1m={math.exp(-new_sigma):.3f} T5m={math.exp(-5.0 * new_sigma):.3f}",
            file=sys.stderr,
        )

        if updated != text:
            changed += 1
            if write:
                path.write_text(updated)
            else:
                print(
                    "".join(
                        difflib.unified_diff(
                            text.splitlines(keepends=True),
                            updated.splitlines(keepends=True),
                            fromfile=str(path.relative_to(root)),
                            tofile=str(path.relative_to(root)),
                        )
                    ),
                    end="",
                )

    print(f"{'wrote' if write else 'would change'} {changed} retuned file(s)", file=sys.stderr)
    return 0


def migrate(root: Path, write: bool) -> int:
    changed = 0
    particle_rows = 0
    terrain_rows = 0
    for path in sorted(root.glob("materials/asset-material_*.toml")):
        text = path.read_text()
        document = tomllib.loads(text)
        appearance = document.get("appearance", {})
        transport = appearance.get("transport", {})
        representation = document.get("representation")
        diggable = bool(document.get("diggable", False))
        model = transport.get("model")

        rgba = appearance["color_rgba"]
        red, green, blue, alpha = (int(rgba[index : index + 2], 16) for index in range(0, 8, 2))
        albedo = appearance.get("albedo_texture")
        if albedo:
            luminance, mean_alpha = texture_statistics(pack_texture_source(root, albedo))
        else:
            luminance = 0.2126 * LINEAR[red] + 0.7152 * LINEAR[green] + 0.0722 * LINEAR[blue]
            mean_alpha = 1.0

        tint, sigma = particle_optics(alpha, luminance, mean_alpha)
        sigmas = (sigma, sigma, sigma)
        lines = text.splitlines(keepends=True)

        if representation == "particle" and model == "opaque":
            # The base row already is the particle form.
            capped = min(alpha, CAP_ALPHA_BYTE)
            new_rgba = f"{red:02X}{green:02X}{blue:02X}{capped:02X}"
            set_section_values(
                lines,
                "[appearance]",
                {"color_rgba": f'"{new_rgba}"', "alpha_mode": '"blend"'},
            )
            set_section_values(lines, "[appearance.transport]", {"model": '"absorbing"', **format_sigmas(sigmas)})
            particle_rows += 1
        elif representation == "terrain" and diggable and model == "opaque":
            # The terrain row stays opaque; only the dug particle substitutes this.
            values = {"opacity": f"{tint:.6f}", **format_sigmas(sigmas)}
            present = any(line.strip() == "[appearance.particle_optics]" for line in lines)
            if present:
                set_section_values(lines, "[appearance.particle_optics]", values)
            else:
                append_section(lines, "[appearance.particle_optics]", values)
            terrain_rows += 1
        elif (representation == "particle" or (representation == "terrain" and diggable)) and model is None:
            raise ValueError(f"{path}: a particle-capable material must author an explicit transport")
        else:
            continue

        updated = "".join(lines)
        parsed = tomllib.loads(updated)
        # Prove the narrow text edit produced the intended model.
        new_appearance = parsed["appearance"]
        if representation == "particle":
            assert new_appearance["color_rgba"].upper() == new_rgba
            assert new_appearance["alpha_mode"] == "blend"
            assert new_appearance["transport"]["model"] == "absorbing"
        else:
            assert new_appearance["particle_optics"]["opacity"] == float(f"{tint:.6f}")
            assert new_appearance["particle_optics"]["sigma_r_per_m"] == float(f"{sigma:.6f}")

        if updated != text:
            changed += 1
            if write:
                path.write_text(updated)
            else:
                print(
                    "".join(
                        difflib.unified_diff(
                            text.splitlines(keepends=True),
                            updated.splitlines(keepends=True),
                            fromfile=str(path.relative_to(root)),
                            tofile=str(path.relative_to(root)),
                        )
                    ),
                    end="",
                )

    print(
        f"{'wrote' if write else 'would change'} {changed} file(s): "
        f"{particle_rows} particle form(s), {terrain_rows} terrain particle form(s)",
        file=sys.stderr,
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=PACK_ROOT)
    parser.add_argument("--write", action="store_true", help="apply the migration instead of printing a diff")
    parser.add_argument("--retune", action="store_true", help="apply the P3 opacity cohort retune")
    arguments = parser.parse_args()
    root = arguments.root.resolve()
    return retune(root, arguments.write) if arguments.retune else migrate(root, arguments.write)


if __name__ == "__main__":
    raise SystemExit(main())
