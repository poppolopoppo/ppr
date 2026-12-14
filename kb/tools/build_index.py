#!/usr/bin/env python3
"""Build kb/index.md from the card files."""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def field(text: str, name: str) -> str:
    match = re.search(rf"- \*\*{re.escape(name)}:\*\* (.*)", text)
    return match.group(1).strip() if match else ""


def main() -> int:
    cards = []
    for path in sorted((ROOT / "cards").glob("*.md")):
        text = path.read_text(encoding="utf-8")
        cards.append({
            "id": path.stem,
            "effect": field(text, "effect"),
            "drives": field(text, "drives"),
            "validated": field(text, "validated"),
            "seen": field(text, "seen_in"),
        })
    lines = [
        "# Technique card index",
        "",
        "One line per reusable technique. Retrieve 3–5 cards per material brief.",
        "`validated` becomes true only after the card's minimal graph renders and",
        "its effect is visible in the exported maps.",
        "",
        "| card | effect | drives | validated |",
        "|---|---|---|---|",
    ]
    for card in cards:
        lines.append(f"| [`{card['id']}`](cards/{card['id']}.md) | {card['effect']} | {card['drives']} | {card['validated']} |")
    lines.extend([
        "",
        "## Neighbour documents",
        "",
        "- `kb/needs.md` — 25-material launch set and briefs.",
        "- `kb/conventions.md` — engine/Forge contract, channel packing, colour space, swap contract.",
        "- `kb/nodes.md` — verified Material Maker node vocabulary.",
        "- `kb/stats.md` — corpus frequencies, chains, parameter ranges.",
        "- `kb/ptex-format.md` — observed `.ptex` schema.",
        "- `kb/card_graphs/` — one minimal graph per card.",
        "- `skill/gates/` — executable tiling, channel and contact-sheet gates.",
    ])
    (ROOT / "index.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {ROOT / 'index.md'} with {len(cards)} cards")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
