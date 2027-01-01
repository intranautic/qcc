#!/usr/bin/env python3
"""Compile-and-reject fixtures for qcc diagnostics and artifact handling.

Every C file under tests/negative must be rejected by both GCC and qcc.  qcc
must print no stdout, emit exactly one located diagnostic on stderr, avoid
sanitizer reports, and leave no output object behind.
"""

import glob
import os
import re
import subprocess
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Resolve before any test runs in a temporary cwd; a relative QCC_BUILD_DIR is
# relative to the caller's shell, not to the per-case working directory.
BUILD = os.path.abspath(os.environ.get("QCC_BUILD_DIR", REPO))
QCC = os.path.join(BUILD, "qcc")
FIXTURES = os.path.join(REPO, "tests", "negative")
LOCATED = re.compile(r"^\S+:\d+:\d+: error: ")
SANITIZER = re.compile(
    r"(AddressSanitizer|LeakSanitizer|ThreadSanitizer|MemorySanitizer"
    r"|runtime error:|SUMMARY: UndefinedBehaviorSanitizer)"
)


def run(cmd, cwd=None, timeout=20):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                          timeout=timeout)


class Negative(unittest.TestCase):
    def test_invalid_fixtures(self):
        fixtures = sorted(glob.glob(os.path.join(FIXTURES, "*.c")))
        self.assertGreater(len(fixtures), 0)
        for src in fixtures:
            name = os.path.basename(src)
            with self.subTest(fixture=name), \
                    tempfile.TemporaryDirectory() as tmp:
                out = os.path.join(tmp, "out.o")
                # Prove the fixture really is invalid C under the system compiler.
                gcc = run(["gcc", "-std=c99", "-pedantic-errors",
                           "-fsyntax-only", src], cwd=tmp)
                self.assertNotEqual(
                    gcc.returncode, 0,
                    "negative fixture accepted by gcc: %s\n%s"
                    % (name, gcc.stderr))

                result = run([QCC, src, "-c", "-o", out], cwd=tmp)
                self.assertGreater(
                    result.returncode, 0,
                    "qcc accepted invalid fixture %s\nstdout:\n%s\nstderr:\n%s"
                    % (name, result.stdout, result.stderr))
                self.assertEqual(
                    result.stdout, "",
                    "qcc wrote diagnostics to stdout for %s" % name)
                located = [line for line in result.stderr.splitlines()
                           if LOCATED.match(line)]
                self.assertEqual(
                    len(located), 1,
                    "expected one located diagnostic for %s, got %d\n%s"
                    % (name, len(located), result.stderr))
                self.assertNotRegex(
                    result.stderr, SANITIZER,
                    "sanitizer report while rejecting %s\n%s"
                    % (name, result.stderr))
                self.assertFalse(
                    os.path.exists(out),
                    "failed compilation left output artifact for %s" % name)


if __name__ == "__main__":
    unittest.main(verbosity=2)
