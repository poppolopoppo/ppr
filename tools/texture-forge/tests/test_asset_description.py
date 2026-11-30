import re
import tomllib
from pathlib import Path

FORGE = Path(__file__).resolve().parents[1]
ROOT = FORGE.parents[1]
GUIDE = FORGE / "docs/ADDING-A-MATERIAL.md"
SKILL = ROOT / ".opencode/skills/texture-authoring/SKILL.md"
PROVENANCE = ROOT / "assets/worldgen/default/PROVENANCE.md"
FIXTURE = FORGE / "tests/fixtures/pack"

# These are the inputs or implementation sites that determine the fact, not
# downstream copies such as manifests of generated files and QA reports.
AUTHORED_IN = {
    "Asset key": "`pack.toml` → `[assets.<key>]`",
    "Source path": "`textures/*.toml` → `source`",
    "Role": "`textures/*.toml` → `role`",
    "Dimensions": "`textures/*.dds` → DDS header",
    "Channel layout": "`forge/cook/arh.py` → `build`",
    "Height scale": "`materials/*.toml` → `appearance.height_scale_m`",
    "Roughness semantics": "`assets/shaders/grid_tiles.slang` → `terrainMaterialRoughness`",
    "Emissive mask": "`forge pack` / `forge all` → authored and explicit selections",
    "Generation recipe": "`forge/structure.py` → `FAMILY_OF`",
    "Seed": "`forge generate --seed` → selection for the run",
}


def _active_docs():
    for path in [FORGE / "README.md", *sorted((FORGE / "docs").glob("*.md")), SKILL, PROVENANCE]:
        if path.is_file():
            text = path.read_text(encoding="utf-8")
            if not any(line.startswith("> Historical provider documentation.") for line in text.splitlines()[:4]):
                yield path, text


def test_each_fact_has_one_authored_owner_and_one_documented_home():
    text = GUIDE.read_text(encoding="utf-8")
    _, table = text.split("| Fact | Authored in | Documented in |\n", 1)
    rows = [line.strip("|").split(" | ") for line in table.split("\n\n", 1)[0].splitlines()[1:]]
    rows = [[cell.strip() for cell in row] for row in rows]
    assert sorted(fact for fact, _, _ in rows) == sorted(AUTHORED_IN)

    docs = dict(_active_docs())
    for fact, owner, link in rows:
        assert owner == AUTHORED_IN[fact], fact
        anchor = "#" + fact.lower().replace(" ", "-")
        assert link == f"[{fact}]({anchor})"
        heading = re.compile(rf"^#{{1,6}} {fact}\s*$", re.M | re.I)
        homes = [path for path, doc in docs.items() for _ in heading.finditer(doc)]
        assert homes == [GUIDE], f"{fact}: expected just one contract section in {GUIDE}, got {homes}"


def test_active_docs_refer_to_descriptor_fields_without_copying_values():
    manifest = tomllib.loads((FIXTURE / "pack.toml").read_text(encoding="utf-8"))
    descriptors = [
        tomllib.loads((FIXTURE / asset["descriptor"]).read_text(encoding="utf-8"))
        for asset in manifest["assets"].values()
        if asset["kind"] == "image.texture"
    ]
    sources = [descriptor["source"] for descriptor in descriptors]
    assert len(sources) == len(set(sources)), "fixture source paths must have distinct descriptor owners"
    concrete_source = re.compile(r"\btextures/[a-zA-Z0-9_./-]+\.dds\b")
    assignment = re.compile(
        r"\b(?:schema_version|source|role|height_scale_m|roughness|emissive_rgb|emissive_strength)`?"
        r"\s*=\s*[\"'\d\[]"
    )
    height_literal = re.compile(
        r"\b(?:\d+(?:\.\d+)?\s*m\s+(?:authored\s+)?height scale"
        r"|height scale (?:is|of) \d+(?:\.\d+)?\s*m)\b",
        re.I,
    )

    for path, text in _active_docs():
        assert concrete_source.search(text) is None, f"{path}: copied DDS source path"
        assert assignment.search(text) is None, f"{path}: copied descriptor assignment"
        assert height_literal.search(text) is None, f"{path}: copied material height scale"
