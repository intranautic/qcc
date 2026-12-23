#!/usr/bin/env python3
"""Tests for the bounded delta-debugging minimizer."""

import os
import sys
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "tools"))

import fuzz_minimize


class MinimizeTests(unittest.TestCase):
    def test_line_chunk_removal(self):
        source = (
            "/* long preamble comment\n"
            "   with several lines of noise */\n"
            "int unused_global = 123;\n"
            "int main(void) {\n"
            "    BUG_HERE;\n"
            "    return 0;\n"
            "}\n"
            "/* trailing noise */\n"
        )
        before = source
        result = fuzz_minimize.minimize_source(
            source, lambda text: "BUG_HERE" in text,
            time_budget=5.0, max_evaluations=200)
        self.assertIn("BUG_HERE", result.source)
        self.assertLess(len(result.source), len(source))
        self.assertTrue(result.improved)
        self.assertEqual(source, before)

    def test_token_and_character_deletion(self):
        source = "alpha beta gamma BUG_HERE delta\n"
        result = fuzz_minimize.minimize_source(
            source,
            lambda text: "alpha" in text and "BUG_HERE" in text,
            time_budget=5.0, max_evaluations=500)
        self.assertIn("alpha", result.source)
        self.assertIn("BUG_HERE", result.source)
        self.assertNotIn("delta", result.source)
        self.assertLess(len(result.source), len(source))
        self.assertTrue(result.improved)

    def test_determinism_and_original_unchanged(self):
        source = "int x = 1;\nint keep_me = 2;\nint y = 3;\n"
        before = source
        first = fuzz_minimize.minimize_source(
            source, lambda text: "keep_me" in text, max_evaluations=200)
        second = fuzz_minimize.minimize_source(
            source, lambda text: "keep_me" in text, max_evaluations=200)
        self.assertEqual(first.source, second.source)
        self.assertEqual(first.evaluations, second.evaluations)
        self.assertEqual(source, before)
        self.assertIn("keep_me", first.source)

    def test_budget_respected(self):
        source = "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\n"
        limited = fuzz_minimize.minimize_source(
            source, lambda text: True, max_evaluations=3, time_budget=5.0)
        self.assertLessEqual(limited.evaluations, 3)
        self.assertTrue(limited.budget_exhausted)
        self.assertTrue(limited.improved)

        false_result = fuzz_minimize.minimize_source(
            source, lambda text: False, max_evaluations=50)
        self.assertEqual(false_result.source, source)
        self.assertFalse(false_result.improved)

        zero = fuzz_minimize.minimize_source(
            source, lambda text: True, time_budget=0.0)
        self.assertEqual(zero.source, source)
        self.assertFalse(zero.improved)
        self.assertEqual(zero.evaluations, 0)
        self.assertTrue(zero.budget_exhausted)


if __name__ == "__main__":
    unittest.main()
