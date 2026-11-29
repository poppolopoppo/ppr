from forge.gems import GEM_SET, GEM_SPEC


def test_eight_gem_recipes():
    expected = frozenset({
        "crystal", "diamond", "emerald", "ruby",
        "azurite", "fluorite", "clear_quartz", "sulfur",
    })

    assert isinstance(GEM_SET, frozenset)
    assert GEM_SET == expected
    assert GEM_SPEC.keys() == expected
