"""Gate/height-adoption tests for the stylized exporter."""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import ppr_export_stylized as E
from forge.diffusion.channels import _wrap_gauss_np
from forge.diffusion.shading_inversion import normal_magnitude, relight_corr
import test_shading_inversion as T


def test_decide_adopt() -> None:
    assert E.decide_adopt("emerald", 0.30, 0.10) is True
    assert E.decide_adopt("emerald", 0.05, 0.10) is False   # degenerate
    assert E.decide_adopt("basalt", 0.30, 0.10) is False    # no margin
    assert E.decide_adopt("basalt", 0.62, 0.40) is True
    assert E.decide_adopt("basalt", 0.45, 0.30) is False    # below 0.5
    # flat fluids/gases must keep v6 even with a strong correlation
    assert E.decide_adopt("oxygen", 0.90, 0.0) is False
    assert E.decide_adopt("natural_gas", 0.90, 0.0) is False
    assert E.decide_adopt("brine", 0.90, 0.0) is False


def test_adopt_height_picks_solved() -> None:
    I, rho, _, _, h_true, h0 = T.build_case()
    anchor = 0.22
    h, info = E.adopt_height("emerald", I, rho, h0, anchor)
    assert info["adopted"] is True
    assert abs(float(h.mean())) < 1e-3
    m = normal_magnitude(h)
    assert 0.6 * anchor - 0.01 <= m <= 1.6 * anchor + 0.01, m
    # phase-1 ships the solved field, not the input v6 field
    assert float(np.abs(h - (h0 - h0.mean())).mean()) > 1e-4
    assert abs(info["corr_solved"] - relight_corr(h, I, rho)) < 1e-3


def test_adopt_height_rejects_degenerate() -> None:
    I = np.full((64, 64, 3), 0.5, np.float32)
    rho = I.copy()
    h_v6 = np.zeros((64, 64), np.float32)
    h, info = E.adopt_height("basalt", I, rho, h_v6, 0.27)
    assert info["adopted"] is False
    assert np.allclose(h, h_v6)


def main() -> int:
    test_decide_adopt()
    test_adopt_height_picks_solved()
    test_adopt_height_rejects_degenerate()
    print("PASS test_adopt_height")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
