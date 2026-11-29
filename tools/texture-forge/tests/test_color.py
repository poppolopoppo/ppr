import numpy as np

from forge.color import hsv, hsv_merge


def test_rgb_hsv_round_trip_for_representable_colours():
    rgb = np.array([[[255, 0, 0], [128, 128, 128]],
                    [[0, 255, 0], [255, 255, 255]]], dtype=np.float32) / 255

    np.testing.assert_array_equal(hsv_merge(*hsv(rgb)), rgb)
