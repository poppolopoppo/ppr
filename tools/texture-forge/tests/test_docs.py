import re
from pathlib import Path
from urllib.parse import unquote, urlsplit

import pytest

FORGE = Path(__file__).resolve().parents[1]
ROOT = FORGE.parents[1]


@pytest.mark.parametrize(
    "relative",
    [
        "tools/texture-forge/README.md",
        "tools/texture-forge/docs/ADDING-A-MATERIAL.md",
        "tools/texture-forge/docs/OPERATIONS.md",
        "tools/texture-forge/docs/README.md",
        ".opencode/skills/texture-authoring/SKILL.md",
        "assets/worldgen/default/PROVENANCE.md",
    ],
)
def test_forge_doc_links_resolve(relative):
    document = ROOT / relative
    assert document.is_file(), f"{relative}: missing documentation"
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


def test_skill_owns_the_workflow_and_material_guide_owns_the_descriptor_contract():
    guide = (FORGE / "docs/ADDING-A-MATERIAL.md").read_text(encoding="utf-8")
    for field in ("schema_version", "source", "role"):
        assert f"`{field}`" in guide
    assert "```sh" not in guide
    skill = ROOT / ".opencode/skills/texture-authoring/SKILL.md"
    assert skill.is_file(), "the material guide needs a texture-authoring skill"
    text = skill.read_text(encoding="utf-8")
    for verb in ("generate", "pack", "cook", "publish", "validate", "recover"):
        assert f'"$forge" {verb} ' in text
