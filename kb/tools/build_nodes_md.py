#!/usr/bin/env python3
"""Build kb/nodes.md from Material Maker's own .mmg definitions."""

from __future__ import annotations

import collections
import glob
import json
import os
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFS = ROOT / "raw" / "node_defs"

BUILTIN = {
    "graph": ("inline subgraph instance", "nested graph; paramN via remote widgets"),
    "ios": ("subgraph input/output boundary", "ports define names/types"),
    "remote": ("exposed parameter proxy", "widgets link paramN to inner controls"),
    "buffer": ("intermediate render buffer", "size is a power-of-two exponent"),
    "reroute": ("connection routing only", "no effect"),
    "switch": ("selects one of several inputs", "boolean/enum switch"),
    "iterate_buffer": ("feedback/iteration buffer", "repeats a graph N times"),
    "portal": ("graph link", "connects distant graph regions"),
    "image": ("raster image source", "loads an image"),
    "text": ("text image source", "renders text"),
    "comment": ("editor annotation", "no effect"),
    "comment_line": ("editor annotation line", "no effect"),
    "export": ("export helper", "declares export targets"),
    "shader": ("custom GLSL shader node", "shader_model defines inputs/outputs/params"),
    "sdf": ("signed-distance-function builder", "SDF graph"),
    "debug": ("preview/debug node", "inspection only"),
    "material": ("static PBR material output", "albedo/metallic/roughness/emission/normal/ao/height ports"),
    "material_export": ("legacy material output", "same channel ports"),
    "material_tesselated": ("static PBR output with displacement preview", "same channel ports"),
}

OVERRIDES = {
    "tones": "Levels/tones remap: in_min/in_mid/in_max to out_min/out_max.",
    "gaussian_blur": "Separable Gaussian blur.",
    "gradient": "Generates a gradient ramp image with repeat/rotation.",
    "smooth_curvature2": "Smooth curvature from a height map.",
    "normal_map2": "Generates a tangent-space normal map from a height map.",
    "normal_map": "Generates a tangent-space normal map from a height map (older variant).",
    "occlusion2": "Generates an ambient-occlusion map from a height map.",
    "dirt": "Composite dirt/noise generator.",
    "fast_blur": "Approximated Gaussian blur.",
    "hbao": "Horizon-based ambience occlusion from a height map.",
    "bevel": "Adds an edge bevel to a mask using a custom curve.",
    "anisotropic_kuwahara": "Edge-preserving anisotropic Kuwahara smoothing.",
    "fill2": "Fills areas enclosed by white outlines.",
    "clouds_noise": "Composite cloud noise generator.",
    "auto_tones": "Finds input min/max and tone-maps to the full 0..1 range.",
    "multi_warp": "Warps an input by the derivative of a second height map, iteratively.",
    "smooth_curvature": "Smooth curvature from a height map.",
    "tones_step": "Emphasizes dark/light tones around a value with a width.",
    "splatter": "Scatters random instances of an input with random scale/rotation.",
}

ALIASES = [
    ("blend", "blend2", "Blend"),
    ("fbm", "fbm2", "fbm3", "fbm4", "FBM"),
    ("normal_map", "normal_map2", "Normal map"),
    ("occlusion", "occlusion2", "Ambient occlusion"),
    ("smooth_curvature", "smooth_curvature2", "Smooth curvature"),
    ("transform", "transform2", "Transform"),
    ("uniform", "uniform_greyscale", "Uniform"),
    ("tile2x2", "tiler", "Tiling"),
    ("splatter", "circle_splatter", "Scatter"),
    ("material", "material_export", "material_tesselated", "Material output"),
]


def strip_trailing(text: str) -> str:
    out = []
    in_string = False
    escaped = False
    index = 0
    while index < len(text):
        char = text[index]
        if in_string:
            out.append(char)
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == '"':
                in_string = False
            index += 1
            continue
        if char == '"':
            in_string = True
            out.append(char)
            index += 1
            continue
        if char == ",":
            look = index + 1
            while look < len(text) and text[look] in " \t\r\n":
                look += 1
            if look < len(text) and text[look] in "]}":
                index += 1
                continue
        out.append(char)
        index += 1
    return "".join(out)


def load_definition(path: str) -> dict:
    return json.loads(strip_trailing(Path(path).read_text(encoding="utf-8")))


def describe(definition: dict) -> tuple[str, str, str, str]:
    shader = definition.get("shader_model", {})
    if not isinstance(shader, dict):
        shader = {}
    description = (shader.get("longdesc") or shader.get("shortdesc") or
                   definition.get("longdesc") or definition.get("shortdesc") or "").strip()
    description = re.sub(r"\s+", " ", description)
    inputs = ",".join(str(item.get("type", "?")) for item in shader.get("inputs", []) if isinstance(item, dict))
    outputs = ",".join(str(item.get("type", "?")) for item in shader.get("outputs", []) if isinstance(item, dict))
    params = [str(name) for name in definition.get("parameters", {}).keys()]
    return description, inputs, outputs, ", ".join(params[:10])


def main() -> int:
    stats = json.loads((ROOT / "stats.json").read_text(encoding="utf-8"))
    counts = {item["type"]: item for item in stats["node_types"]}
    definitions = {}
    for path in glob.glob(str(DEFS / "*.mmg")):
        name = os.path.splitext(os.path.basename(path))[0]
        try:
            definitions[name] = load_definition(path)
        except Exception as error:
            definitions[name] = {"_error": str(error)}

    lines = [
        "# Node vocabulary",
        "",
        "Generated from Material Maker's own `.mmg` definitions under",
        "`kb/raw/node_defs/` and the structural counts in `kb/stats.json`.",
        "A node type is listed only if it appears in the harvested graphs.",
        "Descriptions are Material Maker's own where available; `UNVERIFIED` marks",
        "types with no definition text. Parameters are the definition's names.",
        "",
        "## Aliases and variants",
        "",
        "| family | node types | notes |",
        "|---|---|---|",
        "| Blend | `blend`, `blend2` | `blend` is the older 2-input + mask node; `blend2` has multi-input amounts and is the dominant mixer. |",
        "| FBM | `fbm`, `fbm2`, `fbm3`, `fbm4` | Same family; parameter sets and noise modes differ. `fbm2` is the most used. |",
        "| Normal | `normal_map`, `normal_map2` | `normal_map2` dominates; `normal_map` is the older node. |",
        "| AO | `occlusion`, `occlusion2` | `occlusion2` is the common older AO; `hbao` is the modern path. |",
        "| Curvature | `smooth_curvature`, `smooth_curvature2` | `smooth_curvature2` dominates. |",
        "| Transform | `transform`, `transform2` | `transform2` dominates. |",
        "| Uniform | `uniform`, `uniform_greyscale` | Colour vs grayscale constant. |",
        "| Tiling | `tiler`, `tile2x2` | `tiler` places random instances; `tile2x2` builds a 4-image atlas. |",
        "| Scatter | `splatter`, `circle_splatter` | Random scatter vs circle/spiral placement. |",
        "| Material | `material`, `material_tesselated`, `material_export` | `material_tesselated` previews height as displacement; channel ports are the same. |",
        "",
        "## Semantic table",
        "",
        "Sorted by number of materials that contain the type. `occ` counts all",
        "instances including nested subgraphs. `in → out` uses Material Maker port",
        "types (`f` grayscale, `rgb`, `rgba`, `sdf2d`, ...).",
        "",
        "| type | mats | description | in → out | key params |",
        "|---|---:|---|---|---|",
    ]

    observed = sorted(counts.values(), key=lambda item: (-item["materials"], -item["occurrences"], item["type"]))
    for item in observed:
        node_type = item["type"]
        if node_type.startswith("website:"):
            continue
        if node_type in BUILTIN:
            description, params = BUILTIN[node_type]
            lines.append(f"| `{node_type}` | {item['materials']} | {description} | — | {params} |")
            continue
        definition = definitions.get(node_type)
        if definition is None:
            lines.append(f"| `{node_type}` | {item['materials']} | UNVERIFIED — no definition file | — | — |")
            continue
        description, inputs, outputs, params = describe(definition)
        description = OVERRIDES.get(node_type, description) or "UNVERIFIED"
        lines.append(f"| `{node_type}` | {item['materials']} | {description} | `{inputs}` → `{outputs}` | {params} |")

    lines.extend([
        "",
        "## Custom embedded types",
        "",
        "`website:<id>` nodes are community-authored node types embedded in individual",
        "graphs. They have no repository definition and are treated as opaque custom",
        "subgraphs. They are not used as canonical nodes in cards.",
        "",
        "| type | materials | occurrences | example material ids |",
        "|---|---:|---:|---|",
    ])
    for item in observed:
        if not item["type"].startswith("website:"):
            continue
        examples = item.get("seen_in", [])
        lines.append(f"| `{item['type']}` | {item['materials']} | {item['occurrences']} | {', '.join(map(str, examples[:5]))} |")

    lines.extend([
        "",
        "## Reading notes",
        "",
        "- A definition's `shader_model.name` is the human name (for example `FBM Noise`), while the node type is the file basename (`fbm2`).",
        "- Ports are ordered as listed by the definition; `.ptex` connections use zero-based indices.",
        "- `paramN` on `graph`/`remote` instances is not a real parameter name; resolve it through the nested graph's `widgets`.",
        "- `material` and `material_tesselated` are outputs, not effects. Ports 0–6 map to albedo, metallic, roughness, emission, normal, AO, height.",
        "- Do not infer a node's behaviour from its instance name (`graph_2`, `blend_7`). Use its `type`.",
    ])
    (ROOT / "nodes.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {ROOT / 'nodes.md'} with {len(observed)} observed types")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
