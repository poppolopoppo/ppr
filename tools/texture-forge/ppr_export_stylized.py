"""Temporary import bridge for the legacy recipe tests and QA scripts."""

import sys

import _legacy_exporter

# Legacy callers also override paths on this module during tests.
sys.modules[__name__] = _legacy_exporter
