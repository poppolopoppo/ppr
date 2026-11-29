from pathlib import Path
from shutil import copytree

import pytest


@pytest.fixture
def fixture_pack(tmp_path):
    source = Path(__file__).parent / "fixtures" / "pack"
    return copytree(source, tmp_path / "pack")
