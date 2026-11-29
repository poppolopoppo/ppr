import re
from pathlib import Path
from urllib.parse import unquote, urlsplit

import pytest

FORGE = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize("relative", ["README.md", "docs/ADDING-A-MATERIAL.md", "docs/OPERATIONS.md"])
def test_forge_doc_links_resolve(relative):
    document = FORGE / relative
    text = document.read_text(encoding="utf-8")
    links = re.findall(r"(?<!!)\[[^\]\n]+\]\(([^)\s]+)\)", text)
    assert links, f"{relative}: expected links to related Forge documentation"
    for link in links:
        target = urlsplit(link)
        if target.scheme or target.netloc:
            continue
        path = document.parent / unquote(target.path) if target.path else document
        assert path.exists(), f"{relative}: broken link {link}"
        if path.suffix == ".md" and target.fragment:
            headings = re.findall(r"^#{1,6} (.+)$", path.read_text(encoding="utf-8"), re.MULTILINE)
            anchors = {re.sub(r"[^\w -]", "", heading.lower()).replace(" ", "-") for heading in headings}
            assert unquote(target.fragment) in anchors, f"{relative}: unknown heading {link}"


def test_material_guide_names_verbs_and_descriptor_fields():
    guide = (FORGE / "docs/ADDING-A-MATERIAL.md").read_text(encoding="utf-8")
    for verb in ("generate", "pack", "cook", "publish", "validate", "recover"):
        assert f"`forge {verb}`" in guide
    for field in ("schema_version", "source", "role"):
        assert f"`{field}`" in guide
