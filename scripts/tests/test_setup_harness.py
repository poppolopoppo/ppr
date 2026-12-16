import json
import unittest
from unittest.mock import patch

from scripts import setup_harness as setup


def registry(root):
    return json.dumps({"data": [
        {"id": name, "source": {"path": str(root / ".opencode/plugins" / f"{name}.js")},
         "state": {"status": "active"}}
        for name in ("ppr-clice", "ppr-metrics")
    ]})


class HarnessTests(unittest.TestCase):
    @patch.object(setup.time, "sleep")
    def test_cold_registry_can_finish_discovery(self, sleep):
        with patch.object(setup, "run", side_effect=[
                "opencode v2.5.1", '{"data":[]}', registry(setup.ROOT)]):
            setup.plugins()
        sleep.assert_called_once()

    @patch.object(setup.time, "sleep")
    def test_same_plugin_ids_from_other_checkout_do_not_pass(self, sleep):
        with patch.object(setup, "run", side_effect=lambda *args: (
                "opencode v2.5.1" if "--version" in args else registry(setup.ROOT.parent))):
            with self.assertRaisesRegex(ValueError, "inactive checkout plugins"):
                setup.plugins()

    def test_wrong_version_fails_before_discovery(self):
        with patch.object(setup, "run", return_value="1.2.3"):
            with self.assertRaisesRegex(ValueError, "OpenCode V2"):
                setup.plugins()
