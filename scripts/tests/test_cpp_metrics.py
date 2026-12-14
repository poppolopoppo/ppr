import contextlib
import io
import unittest
from unittest.mock import patch

from scripts import cpp_metrics as metrics


class MetricsTests(unittest.TestCase):
    def test_module_logical_tokens(self):
        try:
            import lizard  # noqa: F401
        except ImportError:
            self.skipTest("Run with the metrics venv")
        for op in ("&&", "||", "and", "or"):
            code = f'''export module test;
            export namespace demo {{
              bool f(bool a, bool b) {{
                // and or
                auto s = "and or";
                if (a {op} b) return true;
                return false;
              }}
            }}'''
            row, = metrics.analyze("test.cppm", code)
            self.assertEqual(row["cc"], 3)
            self.assertGreater(row["volume"], 0)

    def test_nested_fields_are_not_outer_fields(self):
        def row(symbol, kind, start, end):
            return dict(symbol=symbol, kind=kind, startLine=start, endLine=end)
        rows = [row("owner", "Class", 1, 25), row("inner", "Struct", 2, 10),
                row("nested", "Field", 6, 6), row("x", "Field", 11, 11)]
        with patch.object(metrics, "outline", return_value=rows):
            self.assertEqual(set(metrics.direct_members("test.cpp", "owner")), {"x"})

    def test_longest_multiple_inheritance_path(self):
        def node(name, *bases):
            return dict(root=dict(name=name, symbol=name), subtypes=[],
                        supertypes=[dict(symbol=b) for b in bases])
        tree = {"B": node("B"), "C": node("C", "B")}
        with patch.object(metrics, "query", side_effect=lambda _, key: tree[key]):
            with contextlib.redirect_stdout(io.StringIO()) as out:
                metrics.hierarchy(node("A", "B", "C"))
        self.assertIn("DIT 2", out.getvalue())

    def test_cohesion_uses_fields_calls_and_isolated_methods(self):
        refs = [dict(file=str(metrics.ROOT / "game/test.cpp"), line=n) for n in (1, 5, 23)]
        spans = {key: ("game/test.cpp", line, line + 2)
                 for key, line in zip("abcd", (1, 5, 9, 13))}
        with patch.object(metrics, "query", return_value={"references": refs}):
            with contextlib.redirect_stdout(io.StringIO()) as out:
                metrics.cohesion({"x"}, spans, [("b", "c")])
        self.assertIn("LCOM4 proxy 2", out.getvalue())
        self.assertIn("game/test.cpp 1", out.getvalue())

    def test_diff_preserves_overloads_and_ignores_line_shifts(self):
        first = dict(name="f", signature="f(int)", cc=2, cognitive=1, nloc=4,
                     volume=50, nesting=1, params=1, line=4)
        second = dict(first, signature="f(double)")
        delta = list(metrics.changes([first, second], [dict(second, line=12), dict(first, cc=5)]))
        self.assertEqual(len(delta), 1)
        self.assertIn("cc 2→5", delta[0][1])

    def test_no_stale_semantic_results(self):
        with patch.object(metrics, "run", return_value='{"stale":["x.cpp"],"result":{}}'):
            with self.assertRaisesRegex(ValueError, "Stale"):
                metrics.query("type-hierarchy", "T")

    def test_scope_and_path(self):
        self.assertEqual(metrics.group("game/Game.Application.cpp"), "production")
        self.assertEqual(metrics.group("game/Game.Tests.cpp"), "tests")
        self.assertEqual(metrics.group("lib/generated/data.cpp"), "generated")
        with self.assertRaises(ValueError):
            metrics.source("../outside.cpp")
