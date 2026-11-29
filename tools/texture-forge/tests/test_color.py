import numpy as np

from forge.color import hsv, hsv_merge
from forge.color import chips_lab, retint


def test_rgb_hsv_round_trip_for_representable_colours():
    rgb = np.array([[[255, 0, 0], [128, 128, 128]],
                    [[0, 255, 0], [255, 255, 255]]], dtype=np.float32) / 255

    np.testing.assert_array_equal(hsv_merge(*hsv(rgb)), rgb)


def test_chip_snap_lands_on_palette_rgb():
    """An off-palette highlight must snap to the chip's RGB, not to a
    colour outside the palette (the Lab-as-RGB misfire).

    The yellow-green highlight below stays far from every chip in Lab space
    after retint's pre-snap transforms, so the pull mask fires. The buggy
    code blended toward Lab triples read as sRGB (a dark brown misfire),
    collapsing the green/blue channels; the fix blends toward the chip's
    actual blue-grey RGB.
    """
    src = np.full((64, 64, 3), 0.45, np.float32)
    src[30:34, 30:34] = [1.0, 0.95, 0.2]
    chips = ["#5C657F", "#393F4F", "#7883A5", "#272A35"]
    out = retint(src, "#5C657F", chips, seed_key="t")
    blended = out[31, 31]

    # Fixed snap pulls toward the blue-grey chip: blue stays high and the
    # result is not the brown Lab-as-RGB misfire (which drives green to ~0
    # and leaves blue well below the chip).
    assert blended[2] > 0.55, f"blue channel collapsed (Lab-as-RGB misfire?): {blended}"
    assert blended[1] > 0.12, f"green channel collapsed toward brown misfire: {blended}"
    assert blended[2] > blended[0], f"expected blue-grey chip tint, got {blended}"

    # the snapped pixel must land ON the palette (the selected chip's RGB),
    # not merely avoid the brown misfire: for these inputs the snap selects
    # chip 2 (pal[2], Lab argmin), so compare distance to that chip's RGB
    # against distance to its Lab-as-RGB misfire
    pal = np.array([[int(c[i:i + 2], 16) for i in (1, 3, 5)]
                    for c in chips], np.float32) / 255.0
    ramp = chips_lab(chips)
    misfire = np.clip(ramp[2] / 255.0, 0, 1)
    assert np.abs(blended - pal[2]).max() < np.abs(blended - misfire).max(), (
        f"snapped pixel did not land on the palette: {blended}")
