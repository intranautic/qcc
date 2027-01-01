#!/usr/bin/env python3
"""Multi-translation-unit link and ABI checks.

Each subdirectory of tests/multi contains a small program spanning several C
files.  qcc compiles each file to an object and the objects are linked with cc;
GCC builds the same directory directly.  Runtime output and exit status must
match.
"""

import glob
import os
import subprocess
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Resolve before any test runs in a temporary cwd; a relative QCC_BUILD_DIR is
# relative to the caller's shell, not to the per-case working directory.
BUILD = os.path.abspath(os.environ.get("QCC_BUILD_DIR", REPO))
QCC = os.path.join(BUILD, "qcc")
FIXTURES = os.path.join(REPO, "tests", "multi")


def run(cmd, cwd=None, timeout=30):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                          timeout=timeout)


class Multi(unittest.TestCase):
    def test_cases(self):
        cases = sorted(
            path for path in glob.glob(os.path.join(FIXTURES, "*"))
            if os.path.isdir(path))
        self.assertGreater(len(cases), 0)
        for case in cases:
            name = os.path.basename(case)
            sources = sorted(glob.glob(os.path.join(case, "*.c")))
            self.assertGreater(len(sources), 1, name)
            with self.subTest(case=name), \
                    tempfile.TemporaryDirectory() as tmp:
                objects = []
                for source in sources:
                    obj = os.path.join(tmp, os.path.basename(source) + ".o")
                    proc = run([QCC, "-I", case, "-c", source, "-o", obj],
                               cwd=tmp)
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    self.assertEqual(proc.stderr, "")
                    objects.append(obj)
                qbin = os.path.join(tmp, "q")
                link = run(["cc"] + objects + ["-o", qbin], cwd=tmp)
                self.assertEqual(link.returncode, 0, link.stderr)

                gbin = os.path.join(tmp, "g")
                gcc = run(["gcc", "-std=c99", "-O0", "-I", case] + sources +
                          ["-o", gbin], cwd=tmp)
                self.assertEqual(gcc.returncode, 0, gcc.stderr)

                qr = run([qbin], cwd=tmp)
                gr = run([gbin], cwd=tmp)
                self.assertEqual((qr.returncode, qr.stdout),
                                 (gr.returncode, gr.stdout),
                                 "multi-TU fixture %s mismatch" % name)


if __name__ == "__main__":
    unittest.main(verbosity=2)
