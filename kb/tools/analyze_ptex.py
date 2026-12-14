#!/usr/bin/env python3
"""Structural extraction from Material Maker `.ptex` graphs.

Reads graphs only. Emits one compact JSON record per material under
kb/parsed/<id>.json plus an aggregate kb/stats.json. A bad file is recorded as
a failure and never stops the batch.
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import statistics
import sys
import traceback
from pathlib import Path
from typing import Any, Iterable

OUTPUT_PORTS = {
    0: "albedo",
    1: "metallic",
    2: "roughness",
    3: "emission",
    4: "normal",
    5: "ao",
    6: "height",
    7: "extra_7",
    8: "extra_8",
}

CHANNEL_COLORS = {"albedo"}
CHANNEL_MASKS = {"ao", "emission"}

COLOR_TYPES = {
    "colorize", "adjust_hsv", "gradient", "brightness_contrast", "invert",
}
MASK_TYPES = {
    "occlusion", "occlusion2", "hbao", "edge_detect", "fill_to_gradient2",
    "fill_to_random_grey2", "fill_to_random_color2", "tones", "auto_tones",
    "tones_step", "quantize", "switch", "math",
}
WARP_TYPES = {
    "warp", "warp2", "multi_warp", "directional_warp", "transform", "transform2",
    "tiler", "tile2x2", "splatter", "circle_splatter", "slope_blur",
    "slope_blur2", "gaussian_blur", "gaussian_blur_hq", "fast_blur",
    "fast_blur_shader", "bevel", "iterate_buffer", "buffer", "reroute", "portal",
    "mirror", "kaleidoscope", "rotate", "scale", "translate",
}
NOISE_TYPES = {
    "fbm", "fbm2", "fbm3", "fbm4", "fbm_variations", "voronoi", "voronoi2",
    "voronoi_triangle", "perlin", "clouds_noise", "clouds_noise2", "wavelet_noise",
    "shape", "uniform", "uniform_greyscale", "gradient", "bricks", "bricks2",
    "bricks3", "bricks_uneven", "bricks_uneven2", "bricks_uneven3",
    "bricks_uneven4", "skewed_bricks", "skewed_uneven_bricks",
}
DERIVE_TYPES = {
    "normal_map", "normal_map2", "normal_map_convert", "normal_blend",
    "normal_blend2", "occlusion", "occlusion2", "hbao", "smooth_curvature",
    "curvature", "slope_blur", "slope_blur2",
}
HEIGHT_TYPES = NOISE_TYPES | WARP_TYPES | {
    "blend", "blend2", "math", "switch", "invert", "brightness_contrast",
    "tones", "auto_tones", "tones_step", "quantize", "bevel", "emboss",
}
OUTPUT_TYPE_PREFIX = "material"


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def is_output(node: dict[str, Any]) -> bool:
    return str(node.get("type", "")).startswith(OUTPUT_TYPE_PREFIX) and "albedo_color" in node.get("parameters", {})


def iter_nodes(graph: dict[str, Any], scope: tuple[str, ...] = ()) -> Iterable[tuple[tuple[str, ...], dict[str, Any]]]:
    for node in graph.get("nodes", []):
        if not isinstance(node, dict):
            continue
        yield scope, node
        if node.get("type") == "graph" and isinstance(node.get("nodes"), list):
            yield from iter_nodes(node, scope + (str(node.get("name", "?")),))


def node_key(scope: tuple[str, ...], node: dict[str, Any]) -> tuple[str, ...]:
    return scope + (str(node.get("name", "?")),)


def compact_params(parameters: dict[str, Any]) -> dict[str, Any]:
    result = {}
    for name, value in parameters.items():
        if isinstance(value, (int, float, bool, str)) or value is None:
            result[name] = value
        elif isinstance(value, dict) and value.get("type") == "Color":
            result[name] = {"type": "Color", "r": value.get("r"), "g": value.get("g"), "b": value.get("b"), "a": value.get("a")}
        elif isinstance(value, dict) and value.get("type") == "Gradient":
            result[name] = {"type": "Gradient", "points": len(value.get("points", [])), "interpolation": value.get("interpolation")}
        elif isinstance(value, list):
            result[name] = f"list[{len(value)}]"
        elif isinstance(value, dict):
            result[name] = f"object[{len(value)}]"
    return result


def scalar_values(value: Any) -> list[float]:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return []
    result = [float(value)]
    if isinstance(value, list):
        result = [float(item) for item in value if isinstance(item, (int, float)) and not isinstance(item, bool)]
    return result


class ScopeGraph:
    def __init__(self, graph: dict[str, Any], scope: tuple[str, ...]):
        self.graph = graph
        self.scope = scope
        self.nodes = {
            str(node.get("name")): node
            for node in graph.get("nodes", [])
            if isinstance(node, dict)
        }
        self.incoming: dict[tuple[str, int], list[dict[str, Any]]] = collections.defaultdict(list)
        for edge in graph.get("connections", []):
            if not isinstance(edge, dict):
                continue
            target = str(edge.get("to", ""))
            try:
                port = int(edge.get("to_port", 0))
            except (TypeError, ValueError):
                continue
            self.incoming[(target, port)].append(edge)

    def source(self, edge: dict[str, Any]) -> dict[str, Any] | None:
        return self.nodes.get(str(edge.get("from", "")))


class Analyzer:
    def __init__(self, graph: dict[str, Any]):
        self.graph = graph
        self.scopes: dict[tuple[str, ...], ScopeGraph] = {}
        self._index_scopes(graph, ())

    def _index_scopes(self, graph: dict[str, Any], scope: tuple[str, ...]) -> None:
        self.scopes[scope] = ScopeGraph(graph, scope)
        for node in graph.get("nodes", []):
            if isinstance(node, dict) and node.get("type") == "graph" and isinstance(node.get("nodes"), list):
                self._index_scopes(node, scope + (str(node.get("name", "?")),))

    def _nested_output_edge(self, scope: tuple[str, ...], output_port: int) -> dict[str, Any] | None:
        nested = self.scopes.get(scope)
        if nested is None:
            return None
        edges = nested.incoming.get(("gen_outputs", output_port), [])
        return edges[0] if edges else None

    def trace(self, scope: tuple[str, ...], name: str, port: int, *, depth: int = 0,
              max_depth: int = 12, seen: set[tuple[tuple[str, ...], str, int]] | None = None,
              max_paths: int = 40) -> list[list[dict[str, Any]]]:
        seen = set() if seen is None else set(seen)
        marker = (scope, name, port)
        if depth >= max_depth or marker in seen:
            return [[]]
        seen.add(marker)
        nested = self.scopes.get(scope)
        if nested is None:
            return [[]]
        node = nested.nodes.get(name)
        if node is None:
            return [[]]

        step = {
            "type": node.get("type"),
            "name": name,
            "scope": "/".join(scope) or ".",
            "params": compact_params(node.get("parameters", {})),
        }
        if node.get("type") == "graph" and isinstance(node.get("nodes"), list):
            edge = self._nested_output_edge(scope + (name,), port)
            if edge is None:
                return [[step]]
            return [[step] + path for path in self.trace(
                scope + (name,), str(edge.get("from", "")), int(edge.get("from_port", 0)),
                depth=depth + 1, max_depth=max_depth, seen=seen, max_paths=max_paths)]

        sources = nested.incoming.get((name, port), [])
        if not sources:
            return [[step]]

        paths: list[list[dict[str, Any]]] = []
        for edge in sources[:max_paths]:
            source = nested.source(edge)
            if source is None:
                continue
            source_name = str(edge.get("from", ""))
            source_port = int(edge.get("from_port", 0))
            if source.get("type") == "graph" and isinstance(source.get("nodes"), list):
                subpaths = self.trace(scope, source_name, source_port, depth=depth,
                                      max_depth=max_depth, seen=seen, max_paths=max_paths)
            else:
                subpaths = self.trace(scope, source_name, source_port, depth=depth + 1,
                                      max_depth=max_depth, seen=seen, max_paths=max_paths)
            for path in subpaths:
                paths.append([step] + path)
                if len(paths) >= max_paths:
                    break
            if len(paths) >= max_paths:
                break
        return paths or [[step]]

    def ancestors(self, scope: tuple[str, ...], name: str, port: int, *,
                  max_depth: int = 12) -> set[tuple[str, ...]]:
        result: set[tuple[str, ...]] = set()

        def visit(cscope: tuple[str, ...], cname: str, cport: int, depth: int, seen: set[tuple[tuple[str, ...], str, int]]) -> None:
            marker = (cscope, cname, cport)
            if depth > max_depth or marker in seen:
                return
            seen.add(marker)
            result.add(cscope + (cname,))
            graph = self.scopes.get(cscope)
            if graph is None:
                return
            node = graph.nodes.get(cname)
            if node is None:
                return
            if node.get("type") == "graph" and isinstance(node.get("nodes"), list):
                edge = self._nested_output_edge(cscope + (cname,), cport)
                if edge is not None:
                    visit(cscope + (cname,), str(edge.get("from", "")), int(edge.get("from_port", 0)),
                          depth + 1, seen)
                return
            for edge in graph.incoming.get((cname, cport), []):
                visit(cscope, str(edge.get("from", "")), int(edge.get("from_port", 0)), depth + 1, seen)

        visit(scope, name, port, 0, set())
        return result


def parameter_summary(records: list[dict[str, Any]]) -> dict[str, Any]:
    by_name: dict[str, list[Any]] = collections.defaultdict(list)
    for node in records:
        for name, value in node.get("parameters", {}).items():
            by_name[name].append(value)

    summary = {}
    for name, values in sorted(by_name.items()):
        numeric = []
        for value in values:
            if isinstance(value, bool):
                continue
            if isinstance(value, (int, float)):
                numeric.append(float(value))
            elif isinstance(value, list):
                numeric.extend(float(item) for item in value if isinstance(item, (int, float)) and not isinstance(item, bool))
        entry: dict[str, Any] = {"count": len(values)}
        if numeric:
            entry.update({
                "min": round(min(numeric), 6),
                "median": round(statistics.median(numeric), 6),
                "max": round(max(numeric), 6),
            })
        non_numeric = [value for value in values if isinstance(value, (str, bool)) or value is None]
        if non_numeric:
            entry["values"] = collections.Counter(map(str, non_numeric)).most_common(8)
        colored = [value for value in values if isinstance(value, dict)]
        if colored:
            entry["structured"] = collections.Counter(str(value.get("type")) for value in colored).most_common(4)
        summary[name] = entry
    return summary


def scale_band(records: list[dict[str, Any]]) -> dict[str, Any]:
    """Heuristic macro/mid/micro split of observed scale-like parameters.

    The split is a tertile of numeric scale parameters in this material, not a
    claim about the node's semantics. It is a navigation aid for the cards.
    """
    entries = []
    for node in records:
        for name, value in node.get("parameters", {}).items():
            if name not in {"scale_x", "scale_y", "radius", "repeat", "count", "tx", "ty",
                            "rows", "columns", "width", "depth"}:
                continue
            values = [float(value)] if isinstance(value, (int, float)) and not isinstance(value, bool) else []
            for item in values:
                # Unit scale is a neutral transform, not a layer scale. Texture
                # resolution exponents are deliberately excluded from this set.
                if item > 0 and not math.isclose(item, 1.0):
                    entries.append((item, node.get("type"), name))
    if not entries:
        return {"method": "none", "bands": []}
    entries.sort()
    n = len(entries)
    cuts = [0, max(1, n // 3), max(1, 2 * n // 3), n]
    labels = ["micro", "mid", "macro"]
    bands = []
    for index, label in enumerate(labels):
        chunk = entries[cuts[index]:cuts[index + 1]]
        if not chunk:
            continue
        bands.append({
            "band": label,
            "min": round(chunk[0][0], 6),
            "max": round(chunk[-1][0], 6),
            "count": len(chunk),
            "node_types": collections.Counter(item[1] for item in chunk).most_common(8),
            "parameters": collections.Counter(item[2] for item in chunk).most_common(8),
        })
    return {"method": "tertile of positive scale-like parameters in this material", "bands": bands}


def analyze_one(material_id: str, text: str, meta: dict[str, Any]) -> dict[str, Any]:
    graph = json.loads(text)
    if not isinstance(graph, dict) or not isinstance(graph.get("nodes"), list):
        raise ValueError("top-level object has no nodes array")
    analyzer = Analyzer(graph)
    flat = list(iter_nodes(graph))
    records = [node for _, node in flat]
    type_counts = collections.Counter(str(node.get("type")) for node in records)

    outputs = [(scope, node) for scope, node in flat if is_output(node)]
    channels: dict[str, Any] = {}
    drives: dict[tuple[str, ...], set[str]] = collections.defaultdict(set)
    for scope, output in outputs:
        for port, channel in OUTPUT_PORTS.items():
            paths = analyzer.trace(scope, str(output.get("name")), port)
            ancestors = analyzer.ancestors(scope, str(output.get("name")), port)
            for key in ancestors:
                drives[key].add(channel)
            if not ancestors - {scope + (str(output.get("name")),)}:
                continue
            chains = []
            for path in paths:
                types = [str(step.get("type")) for step in path]
                chains.append(types)
                for slide in range(3, min(6, len(types)) + 1):
                    for start in range(0, len(types) - slide + 1):
                        chains.append(types[start:start + slide])
            channels[channel] = {
                "direct_sources": sorted({
                    f"{edge.get('from')}:{edge.get('from_port')}"
                    for edge in analyzer.scopes.get(scope, ScopeGraph({}, scope)).incoming.get(
                        (str(output.get("name")), port), [])
                }),
                "path_count": len(paths),
                "node_types": collections.Counter(
                    str(step.get("type")) for path in paths for step in path
                ).most_common(40),
                "paths": paths[:20],
            }

    shader_nodes = []
    for scope, node in flat:
        if node.get("type") != "shader":
            continue
        model = node.get("shader_model", {}) if isinstance(node.get("shader_model"), dict) else {}
        shader_nodes.append({
            "name": node.get("name"),
            "scope": "/".join(scope) or ".",
            "shader_name": model.get("name"),
            "description": model.get("longdesc") or model.get("shortdesc") or "",
            "inputs": [
                {"name": item.get("name"), "type": item.get("type")}
                for item in model.get("inputs", []) if isinstance(item, dict)
            ],
            "outputs": [
                {"type": item.get("type"), "shortdesc": item.get("shortdesc"), "longdesc": item.get("longdesc")}
                for item in model.get("outputs", []) if isinstance(item, dict)
            ],
            "parameters": compact_params(node.get("parameters", {})),
        })

    color_nodes = []
    mask_nodes = []
    for key, channels_set in sorted(drives.items()):
        node = analyzer.scopes.get(key[:-1], ScopeGraph({}, ())).nodes.get(key[-1])
        if node is None:
            continue
        node_type = str(node.get("type"))
        entry = {"type": node_type, "name": key[-1], "scope": "/".join(key[:-1]) or ".", "channels": sorted(channels_set)}
        if channels_set & CHANNEL_COLORS or node_type in COLOR_TYPES:
            color_nodes.append(entry)
        if channels_set & CHANNEL_MASKS or node_type in MASK_TYPES:
            mask_nodes.append(entry)

    params_by_type: dict[str, list[dict[str, Any]]] = collections.defaultdict(list)
    for node in records:
        params_by_type[str(node.get("type"))].append(node)

    return {
        "schema_version": 1,
        "id": material_id,
        "title": meta.get("title"),
        "author": meta.get("author"),
        "license": meta.get("license"),
        "mm_version": meta.get("mm_version"),
        "status": "ok",
        "sha256": sha256_text(text),
        "bytes": len(text.encode("utf-8")),
        "node_count": len(records),
        "connection_count": sum(len(g.graph.get("connections", [])) for g in analyzer.scopes.values()),
        "max_depth": max((len(scope) for scope, _ in flat), default=0),
        "scopes": len(analyzer.scopes),
        "node_types": dict(type_counts.most_common()),
        "node_parameters_by_type": {
            node_type: parameter_summary(nodes) for node_type, nodes in sorted(params_by_type.items())
        },
        "node_parameters": parameter_summary(records),
        "outputs": [
            {
                "name": node.get("name"),
                "type": node.get("type"),
                "scope": "/".join(scope) or ".",
                "parameters": compact_params(node.get("parameters", {})),
            }
            for scope, node in outputs
        ],
        "channels": channels,
        "node_channels": {
            "/".join(key): sorted(values) for key, values in sorted(drives.items())
        },
        "layer_decomposition": {
            "color_mapping": color_nodes[:80],
            "masks": mask_nodes[:80],
            "scale_bands": scale_band(records),
        },
        "custom_shader_nodes": shader_nodes,
    }


def aggregate(parsed: list[dict[str, Any]], failures: list[dict[str, Any]]) -> dict[str, Any]:
    total = len(parsed)
    type_materials = collections.Counter()
    type_occurrences = collections.Counter()
    type_channels = collections.defaultdict(collections.Counter)
    type_params: dict[str, list[dict[str, Any]]] = collections.defaultdict(list)
    chain_counts = collections.Counter()
    chain_channels = collections.defaultdict(collections.Counter)
    chain_examples: dict[str, list[str]] = collections.defaultdict(list)

    for record in parsed:
        seen_types = set()
        for node_type, count in record.get("node_types", {}).items():
            type_occurrences[node_type] += count
            seen_types.add(node_type)
        for node_type in seen_types:
            type_materials[node_type] += 1
        for channel, data in record.get("channels", {}).items():
            for node_type, count in data.get("node_types", []):
                type_channels[node_type][channel] += count
        for node_type, params in record.get("node_parameters_by_type", {}).items():
            entry = {"material": record["id"], "params": params}
            type_params[node_type].append(entry)
        for channel, data in record.get("channels", {}).items():
            for path in data.get("paths", []):
                types = [str(step.get("type")) for step in path]
                for length in range(3, min(6, len(types)) + 1):
                    for start in range(0, len(types) - length + 1):
                        chain = tuple(types[start:start + length])
                        chain_counts[chain] += 1
                        chain_channels[chain][channel] += 1
                        if len(chain_examples[chain]) < 5 and record["id"] not in chain_examples[chain]:
                            chain_examples[chain].append(record["id"])

    node_types = []
    for node_type, occurrences in type_occurrences.most_common():
        params = type_params.get(node_type, [])
        numeric: dict[str, list[float]] = collections.defaultdict(list)
        for entry in params:
            for name, value in entry["params"].items():
                if isinstance(value, dict) and "min" in value and "max" in value:
                    numeric[name].append(float(value["min"]))
                    numeric[name].append(float(value["max"]))
        ranges = {
            name: {"min": round(min(values), 6), "max": round(max(values), 6), "samples": len(values)}
            for name, values in sorted(numeric.items())
        }
        node_types.append({
            "type": node_type,
            "materials": type_materials[node_type],
            "occurrences": occurrences,
            "channels": dict(type_channels[node_type].most_common()),
            "parameter_ranges": ranges,
        })

    chains = []
    for chain, count in chain_counts.most_common(120):
        if count < 3:
            continue
        chains.append({
            "chain": list(chain),
            "count": count,
            "channels": dict(chain_channels[chain].most_common()),
            "seen_in": chain_examples[chain],
        })

    return {
        "schema_version": 1,
        "materials_analyzed": total,
        "failures": failures,
        "node_types": node_types,
        "frequent_chains": chains[:80],
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path("kb"))
    parser.add_argument("--id", action="append", default=[])
    parser.add_argument("--limit", type=int)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    root = args.root.resolve()
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    meta = {str(entry["id"]): entry for entry in manifest.get("materials", [])}
    parsed_dir = root / "parsed"
    parsed_dir.mkdir(parents=True, exist_ok=True)

    ids = args.id or sorted(meta, key=lambda value: int(value))
    if args.limit:
        ids = ids[:args.limit]

    parsed = []
    failures = []
    for index, material_id in enumerate(ids, 1):
        graph_path = root / "raw" / "ptex" / f"{material_id}.ptex"
        try:
            text = graph_path.read_text(encoding="utf-8")
            record = analyze_one(material_id, text, meta.get(material_id, {}))
            (parsed_dir / f"{material_id}.json").write_text(
                json.dumps(record, indent=2, sort_keys=False) + "\n", encoding="utf-8")
            parsed.append(record)
            if not args.quiet:
                print(f"[{index}/{len(ids)}] {material_id}: {record['node_count']} nodes, "
                      f"{len(record['custom_shader_nodes'])} shaders")
        except Exception as error:  # a single bad graph must not stop the batch
            failure = {
                "id": material_id,
                "status": "failed",
                "error": f"{type(error).__name__}: {error}",
                "traceback": traceback.format_exc(limit=4),
            }
            (parsed_dir / f"{material_id}.json").write_text(
                json.dumps(failure, indent=2) + "\n", encoding="utf-8")
            failures.append(failure)
            print(f"[{index}/{len(ids)}] {material_id}: FAILED {error}", file=sys.stderr)

    stats = aggregate(parsed, failures)
    (root / "stats.json").write_text(json.dumps(stats, indent=2, sort_keys=False) + "\n", encoding="utf-8")
    print(f"analyzed {len(parsed)}/{len(ids)}; failures {len(failures)}")
    return 0 if not failures else 2


if __name__ == "__main__":
    raise SystemExit(main())
