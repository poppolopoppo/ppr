"""Real-window regression: PPR_CAPTURE_APP=/path/to/app.game python -m unittest scripts.tests.test_game_capture."""

import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


@unittest.skipUnless(os.getenv("PPR_CAPTURE_APP"), "requires a staged game and a graphics session")
class GameCapture(unittest.TestCase):
    def setUp(self):
        output = tempfile.TemporaryDirectory()
        self.addCleanup(output.cleanup)
        self.png = Path(output.name) / "frame.png"
        self.sidecar = self.png.with_suffix(".pprbasin")

    def capture(self, *, repro=True, failure=False, early_exit=False):
        app = Path(os.environ["PPR_CAPTURE_APP"]).resolve(strict=True)
        args = [app, "--worldgen-profile", "lighting_lab_repro", "--no-focus-throttle",
                "--display.width", "1280", "--display.height", "720", "--pixel-scale", "1",
                "--capture-frame", self.png, "--auto-exit", "90" if repro and not early_exit else "10"]
        if repro:
            args.extend(["--repro-ticks", "1000000000" if early_exit else "5"])
        result = subprocess.run(args, cwd=app.parent, capture_output=True, timeout=180)
        log = (result.stdout + result.stderr)[-3000:]
        if failure:
            self.assertGreater(result.returncode, 0, log)
            self.assertIn(b"[fatal] app.run:", result.stderr, log)
        else:
            self.assertEqual(result.returncode, 0, log)

    def test_exit_before_target(self):
        self.capture(failure=True, early_exit=True)
        self.assertFalse(self.png.exists())
        self.assertFalse(self.sidecar.exists())

    def test_png_only(self):
        self.sidecar.write_bytes(b"keep")
        self.capture(repro=False)
        self.assertTrue(self.png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertEqual(self.sidecar.read_bytes(), b"keep")

    def test_repro(self):
        self.capture()
        self.assertTrue(self.png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))
        data = self.sidecar.read_bytes()
        header = struct.Struct("<8s6Id")
        magic, version, rows, records, stride, record_size, edge, cell = header.unpack_from(data)
        self.assertEqual((magic, version, rows, records, stride, record_size),
                         (b"PPRMATTR", 2, 12288, 12288, 96, 64))
        self.assertGreater(edge, 0)
        self.assertGreater(cell, 0)
        self.assertEqual(len(data), header.size + rows * stride + records * record_size)

    def test_collision_preserves_png_and_previous_evidence(self):
        self.sidecar.write_bytes(b"keep")
        self.capture(failure=True)
        self.assertEqual(self.sidecar.read_bytes(), b"keep")
        self.assertTrue(self.png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))

    def test_same_destination(self):
        self.png = self.sidecar
        self.capture(failure=True)
        self.assertFalse(self.sidecar.exists())

    def test_failed_png(self):
        self.png.mkdir()
        self.capture(failure=True)
        self.assertTrue(self.png.is_dir())
        self.assertFalse(self.sidecar.exists())
