#!/usr/bin/env python3
"""Harvest the Material Maker 'Stylized' tag into kb/raw and kb/manifest.json.

Reads listing/detail pages as a browser would, downloads each material's `.ptex`
JSON from the site's own getMaterial endpoint, and fetches its preview image.
No community graph is rendered or exported by this script.
"""

from __future__ import annotations

import argparse
import hashlib
import html
import json
import re
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

BASE = "https://www.materialmaker.org"
TAG_STYLIZED = 256
USER_AGENT = "ppr-kb-harvester/1.0 (+local research; contact: ppr project)"


def fetch(url: str, *, attempts: int = 3, timeout: int = 60) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    last: Exception | None = None
    for attempt in range(1, attempts + 1):
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                return response.read()
        except (urllib.error.URLError, TimeoutError, ConnectionError) as error:
            last = error
            if attempt < attempts:
                time.sleep(1.5 * attempt)
    raise RuntimeError(f"{url}: {last}")


def fetch_text(url: str) -> str:
    return fetch(url).decode("utf-8", errors="replace")


def first(pattern: str, text: str, *, flags: int = re.S) -> str | None:
    match = re.search(pattern, text, flags)
    return html.unescape(match.group(1)).strip() if match else None


def parse_detail(page: str) -> dict[str, Any]:
    title = first(r'<h2 class="text-4xl mb-1\.5">(.*?)</h2>', page)
    author = first(r'Material by</span>\s*<a[^>]*>(.*?)</a>', page)
    date = first(r"<p>\s*((?:January|February|March|April|May|June|July|August|September|"
                 r"October|November|December) \d{1,2}, \d{4})\s*</p>", page)
    version = first(r"Version:\s*([^<]+)", page)
    description = first(r'<div class="description">(.*?)</div>', page)

    licenses = [
        html.unescape(value).strip()
        for value in re.findall(r'href="materials\?license_mask=\d+">([^<]+)</a>', page)
    ]
    tags = [
        html.unescape(value).strip()
        for value in re.findall(r'<div class="tags">(.*?)</div>', page, re.S)
        for value in re.findall(r">([^<>]+)</a>", value)
    ]

    if description:
        description = re.sub(r"<[^>]+>", " ", description)
        description = re.sub(r"\s+", " ", description).strip()

    return {
        "title": title,
        "author": author,
        "published": date,
        "mm_version": version,
        "license": licenses[0] if licenses else None,
        "tags": tags,
        "description": description or "",
    }


def parse_listing(page: str) -> list[dict[str, str]]:
    cards = []
    for match in re.finditer(
        r"<img[^>]+src=\"/data/materials/material_(\d+)\.webp\".*?"
        r"<a href='material\?id=(\d+)'>(.*?)</a>.*?"
        r"author=\d+\">(.*?)</a>",
        page,
        re.S,
    ):
        preview_id, material_id, title, author = match.groups()
        if preview_id != material_id:
            continue
        cards.append({
            "id": material_id,
            "title": html.unescape(title).strip(),
            "author": html.unescape(author).strip(),
        })
    return cards


def sha256(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path("kb"))
    parser.add_argument("--max-pages", type=int, default=40)
    parser.add_argument("--delay", type=float, default=0.25)
    parser.add_argument("--refresh", action="store_true")
    args = parser.parse_args()

    root = args.root.resolve()
    ptex_dir = root / "raw" / "ptex"
    preview_dir = root / "raw" / "previews"
    pages_dir = root / "raw" / "pages"
    ptex_dir.mkdir(parents=True, exist_ok=True)
    preview_dir.mkdir(parents=True, exist_ok=True)
    pages_dir.mkdir(parents=True, exist_ok=True)

    seen: dict[str, dict[str, str]] = {}
    page_count = 0
    for page_index in range(args.max_pages):
        url = f"{BASE}/materials?type=material&count=10&license_mask=0&tag={TAG_STYLIZED}&page={page_index}"
        try:
            page = fetch_text(url)
        except RuntimeError as error:
            print(f"listing page {page_index}: {error}", file=sys.stderr)
            break
        (pages_dir / f"listing-{page_index:02d}.html").write_text(page, encoding="utf-8")
        cards = parse_listing(page)
        if not cards:
            break
        page_count += 1
        new = 0
        for card in cards:
            if card["id"] not in seen:
                seen[card["id"]] = card
                new += 1
        print(f"page {page_index}: {len(cards)} cards, {new} new")
        if new == 0:
            break
        time.sleep(args.delay)

    print(f"listing pages: {page_count}, unique materials: {len(seen)}")

    manifest_path = root / "manifest.json"
    manifest: dict[str, Any] = {
        "source": f"{BASE}/materials?type=material&count=10&license_mask=0&tag={TAG_STYLIZED}",
        "tag": TAG_STYLIZED,
        "listed_pages": page_count,
        "materials": [],
        "failures": [],
    }
    existing: dict[str, Any] = {}
    if manifest_path.is_file():
        try:
            prior = json.loads(manifest_path.read_text())
            existing = {str(entry["id"]): entry for entry in prior.get("materials", [])}
        except (OSError, ValueError, KeyError):
            existing = {}

    for index, (material_id, card) in enumerate(sorted(seen.items(), key=lambda item: int(item[0])), 1):
        ptex_path = ptex_dir / f"{material_id}.ptex"
        preview_path = preview_dir / f"{material_id}.webp"
        detail_path = pages_dir / f"material-{material_id}.html"

        entry = existing.get(material_id, {})
        if args.refresh or not entry:
            entry = {
                "id": material_id,
                "title": card["title"],
                "author": card["author"],
            }

        try:
            if args.refresh or not detail_path.is_file():
                detail_path.write_text(fetch_text(f"{BASE}/material?id={material_id}"), encoding="utf-8")
            detail = parse_detail(detail_path.read_text(encoding="utf-8"))
            entry.update({key: value for key, value in detail.items() if value not in (None, "")})

            if args.refresh or not ptex_path.is_file() or ptex_path.stat().st_size == 0:
                payload = fetch(f"{BASE}/api/getMaterial?id={material_id}")
                response = json.loads(payload)
                graph = response.get("json")
                if not isinstance(graph, str) or not graph.strip():
                    raise RuntimeError("API response has no graph json")
                ptex_path.write_text(graph, encoding="utf-8")
                entry["ptex_sha256"] = sha256(graph.encode("utf-8"))
                entry["ptex_bytes"] = len(graph.encode("utf-8"))
                entry["api_name"] = response.get("name")
                entry["api_type"] = response.get("type")
                entry["api_author_id"] = response.get("author_id")
            else:
                graph = ptex_path.read_text(encoding="utf-8")
                entry.setdefault("ptex_sha256", sha256(graph.encode("utf-8")))
                entry.setdefault("ptex_bytes", len(graph.encode("utf-8")))

            if args.refresh or not preview_path.is_file() or preview_path.stat().st_size == 0:
                preview = fetch(f"{BASE}/data/materials/material_{material_id}.webp")
                preview_path.write_bytes(preview)
                entry["preview_sha256"] = sha256(preview)
                entry["preview_bytes"] = len(preview)

            entry["ptex"] = str(ptex_path.relative_to(root))
            entry["preview"] = str(preview_path.relative_to(root))
            entry["status"] = "ok"
            print(f"[{index}/{len(seen)}] {material_id} {entry.get('title')} ({entry.get('license')})")
        except Exception as error:  # harvest must finish for the rest of the batch
            entry.update({"status": "failed", "error": str(error)})
            manifest["failures"].append({"id": material_id, "error": str(error)})
            print(f"[{index}/{len(seen)}] {material_id} FAILED: {error}", file=sys.stderr)

        manifest["materials"].append(entry)
        time.sleep(args.delay)

    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=False) + "\n", encoding="utf-8")

    credits = ["# Material Maker credits", "",
               "Community materials read for technique extraction. License is the site-declared",
               "license at harvest time; verify before shipping derived assets.", "",
               "| id | title | author | license |", "|---|---|---|---|"]
    for entry in manifest["materials"]:
        credits.append(
            f"| [{entry['id']}]({BASE}/material?id={entry['id']}) | "
            f"{entry.get('title') or ''} | {entry.get('author') or ''} | {entry.get('license') or 'UNKNOWN'} |"
        )
    (root / "credits.md").write_text("\n".join(credits) + "\n", encoding="utf-8")

    ok = sum(1 for entry in manifest["materials"] if entry.get("status") == "ok")
    print(f"downloaded {ok}/{len(manifest['materials'])}; failures {len(manifest['failures'])}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
