import contextlib
import csv
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import reconstruction_quality as quality


class FirstVisibilityTests(unittest.TestCase):
    def test_reports_first_frame_and_worst_in_next_cycle(self):
        samples = np.zeros((9, 1, 2, 3), dtype=np.uint8)
        samples[0, 0, 0] = [2, 12, 4]
        samples[0, 0, 1] = [1, 0, 0]
        samples[2, 0, 0, 1] = 9

        measured = quality.first_visibility(samples, np.zeros_like(samples), (3, 0, 1, 2, 3, 0, 1, 2, 3), 2)

        self.assertEqual((measured.first.peak, measured.first.affected, measured.first.over_tolerance), (12, 2, 1))
        self.assertEqual((measured.worst_phase, measured.worst.peak), (1, 9))
        self.assertEqual((measured.peak_index, measured.peak.x, measured.peak.y, measured.peak.channel), (0, 0, 0, "G"))
        self.assertEqual(measured.first_passing_cycle, (3, 6))

    def test_reports_first_complete_cycle_and_later_regression(self):
        samples = np.zeros((9, 1, 1, 3), dtype=np.uint8)
        samples[5, 0, 0, 1] = 3

        measured = quality.first_visibility(samples, np.zeros_like(samples), (0, 1, 2, 3, 0, 1, 2, 3, 0), 2)

        self.assertEqual(measured.first_passing_cycle, (0, 3))
        self.assertEqual(measured.last_failure, 5)
        samples[2, 0, 0, 1] = 3
        measured = quality.first_visibility(samples, np.zeros_like(samples), (0, 1, 2, 3, 0, 1, 2, 3, 0), 2)
        self.assertIsNone(measured.first_passing_cycle)
        with self.assertRaisesRegex(ValueError, "consecutive phases"):
            quality.first_visibility(samples, np.zeros_like(samples), (0, 1, 1, 2, 3, 0, 1, 2, 3), 2)

    def test_current_only_diagnostic_cannot_score_spatial_accuracy_or_settling(self):
        samples = np.zeros((8, 1, 1, 3), dtype=np.uint8)
        samples[2, 0, 0, 2] = 120
        measured = quality.first_visibility(samples, np.zeros_like(samples), (0, 1, 2, 3, 0, 1, 2, 3), 2)
        output = io.StringIO()

        with patch.object(quality, "measure_pair", return_value=measured), contextlib.redirect_stdout(output):
            quality.main(["--tolerance", "2", "--diagnostic", "current-only", "same-depth-reveal",
                          "capture", "current", "5", "5", "12"])

        report = output.getvalue()
        self.assertIn("## Reveal correctness\n", report)
        self.assertIn("## Held stability\n", report)
        self.assertIn("## Spatial accuracy and settling\n", report)
        self.assertIn("| same-depth-reveal | Unmeasured | Unmeasured |", report)
        self.assertIn("phase-2 peak difference from current-only: 120 codes; later spatial accuracy and settling not established.", report)
        self.assertNotIn("Not settled", report)

    def test_dense_reference_reports_window_worst_pixel_and_passing_cycle(self):
        samples = np.zeros((8, 1, 2, 3), dtype=np.uint8)
        samples[3, 0, 1, 0] = 7
        measured = quality.first_visibility(samples, np.zeros_like(samples), (0, 1, 2, 3, 0, 1, 2, 3), 2)
        output = io.StringIO()

        with patch.object(quality, "measure_pair", return_value=measured), contextlib.redirect_stdout(output):
            quality.main(["--tolerance", "2", "--dense", "same-depth-reveal", "capture", "dense", "5", "5", "12"])

        report = output.getvalue()
        self.assertIn("A5–A12", report)
        self.assertIn("A8 (phase 3), pixel (531, 255), R: 7 codes", report)
        self.assertIn("A9–A12 (8 accepted frames)", report)

    def test_exactly_one_dense_cycle_can_establish_first_passing_cycle(self):
        samples = np.zeros((4, 1, 1, 3), dtype=np.uint8)
        measured = quality.first_visibility(samples, samples, (2, 3, 0, 1), 2)
        self.assertEqual(measured.first_passing_cycle, (0, 3))

    def test_reference_only_reset_at_phase_zero_invalidates_pair(self):
        fields = ("sequence", "phase", "width", "height", "pixel_scale",
                  "joint_tick", "terrain_revision", "reset")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name, reset in (("capture", None), ("reference", 5)):
                arm = root / name
                arm.mkdir()
                with (arm / "frames.csv").open("w", newline="", encoding="utf-8") as stream:
                    writer = csv.writer(stream)
                    writer.writerow(fields)
                    for sequence, phase in enumerate((0, 1, 2, 3, 0, 1, 2, 3), 1):
                        writer.writerow((sequence, phase, 1280, 720, 1, 42, 17, int(sequence == reset)))
                        Image.new("RGB", (1280, 720)).save(arm / f"frame-{sequence:03}.png")

            with self.assertRaisesRegex(ValueError, "reference.*reset.*A5"):
                quality.measure_pair(root / "capture", root / "reference", 1, 1, 8, 2)

    def test_reveal_requires_zero_weight_as_well_as_exact_fp16(self):
        new = np.array([[True, True, False]])
        weight = np.array([[0, .5, .95]], dtype=np.float32)
        old = np.zeros((1, 3, 3), dtype=np.uint16)
        current = old.copy()
        current[0, 0, 2] = 1

        measured = quality.reveal_identity(new, weight, current, old)

        self.assertEqual((measured.newly_visible, measured.nonzero_prior, measured.fp16_mismatch), (2, 1, 1))
        self.assertEqual(measured.max_prior, .5)
        self.assertFalse(measured.passed)
        weight[0, 1] = 0
        self.assertTrue(quality.reveal_identity(new, weight, old, old).passed)

    def test_held_gate_uses_both_range_and_step_without_a_mask(self):
        frames = np.zeros((64, 1, 2, 3), dtype=np.uint8)
        frames[1, 0, 1, 2] = 2
        frames[2:, 0, 1, 2] = 4
        self.assertEqual(quality.held_gate(frames), (4, 2, False))


if __name__ == "__main__":
    unittest.main()
