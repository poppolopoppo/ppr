#!/usr/bin/env python3
"""Mark cards validated by the generated material cohort."""

from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

VALIDATED = {
    "height-first-stack": ["sandstone", "basalt", "granite", "masonry"],
    "gradient-map-coloring": ["sandstone", "gneiss", "crystal", "masonry"],
    "bedded-sediment": ["sandstone", "limestone", "shale", "chalk"],
    "cross-bed-laminae": ["sandstone"],
    "fissile-shale-plates": ["shale"],
    "jointed-columnar-rock": ["basalt", "bedrock"],
    "conchoidal-glass-scars": ["obsidian"],
    "vesicular-pumice": ["pumice"],
    "interlocking-granite": ["granite"],
    "folded-gneiss-ribbons": ["gneiss"],
    "brick-bond": ["masonry"],
    "tiling-safe-warp": ["sandstone", "gneiss", "water"],
    "multi-scale-fbm": ["sandstone", "granite", "dirt"],
    "domain-warp": ["sandstone", "gneiss", "water"],
    "hard-edge-posterize": ["salt", "limestone"],
    "cavity-ao": ["basalt", "masonry", "pumice"],
    "roughness-from-mask": ["sandstone", "copper_ore", "slime"],
    "metal-mask": ["copper_ore", "iron", "uranium_ore"],
    "emissive-mask": ["crystal", "uranium_ore", "magma"],
    "translucent-fake": ["ice", "glass", "salt"],
    "exposed-crystal-pockets": ["crystal", "uranium_ore"],
    "rock-planar-break": ["basalt", "bedrock"],
    "dirt-composite": ["dirt"],
    "water-ripples": ["water"],
    "emissive-fissure": ["magma"],
}


def main() -> int:
    for card_id, materials in VALIDATED.items():
        path = ROOT / "cards" / f"{card_id}.md"
        text = path.read_text(encoding="utf-8")
        if "- **validated:**" not in text:
            raise SystemExit(f"{path}: no validated field")
        text = text.replace("- **validated:** false", "- **validated:** true")
        if "- **validation:**" not in text:
            text = text.replace(
                "- **validated:** true",
                f"- **validation:** fallback renderer; passed gates in {', '.join(materials)}\n"
                "- **validated:** true",
            )
        path.write_text(text, encoding="utf-8")
        print(f"{card_id}: validated ({', '.join(materials)})")
    print(f"validated {len(VALIDATED)} cards")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
