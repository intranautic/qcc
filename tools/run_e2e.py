#!/usr/bin/env python3
"""End-to-end tests for the qcc driver and toolchain."""

import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QCC = os.path.join(REPO, "qcc")
FIXTURES = os.path.join(REPO, "tests", "e2e")
LOCATED = re.compile(r"(^\S+:\d+:\d+: error: |^qcc: error: )")
REJECT = {"reject_global_init.c"}


def run(cmd, cwd=None, env=None, timeout=20):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True,
                          text=True, timeout=timeout)


class E2E(unittest.TestCase):
    def compile_run(self, src, name):
        with tempfile.TemporaryDirectory() as tmp:
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            q = run([QCC, src, "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            g = run(["gcc", "-std=c99", "-O0", src, "-o", gbin], cwd=tmp)
            self.assertEqual(g.returncode, 0, g.stderr)
            qr = run([qbin], cwd=tmp)
            gr = run([gbin], cwd=tmp)
            self.assertEqual((qr.returncode, qr.stdout),
                             (gr.returncode, gr.stdout),
                             "fixture %s mismatch" % name)

    def test_compile_and_run(self):
        fixtures = sorted(glob.glob(os.path.join(FIXTURES, "*.c")))
        self.assertGreater(len(fixtures), 0)
        for src in fixtures:
            name = os.path.basename(src)
            if name in REJECT:
                continue
            with self.subTest(fixture=name):
                self.compile_run(src, name)

    def test_modes(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            e = run([QCC, "-E", src], cwd=tmp)
            self.assertEqual(e.returncode, 0, e.stderr)
            self.assertIn("int fact", e.stdout)
            ir = run([QCC, "--dump-ir", src], cwd=tmp)
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertIn("function w $main", ir.stdout)
            asm_path = os.path.join(tmp, "basic.s")
            s = run([QCC, "-S", src, "-o", asm_path], cwd=tmp)
            self.assertEqual(s.returncode, 0, s.stderr)
            with open(asm_path) as handle:
                self.assertIn("main:", handle.read())
            obj_path = os.path.join(tmp, "basic.o")
            c = run([QCC, "-c", src, "-o", obj_path], cwd=tmp)
            self.assertEqual(c.returncode, 0, c.stderr)
            self.assertGreater(os.path.getsize(obj_path), 0)
            link = run(["cc", obj_path, "-o", os.path.join(tmp, "linked")],
                       cwd=tmp)
            self.assertEqual(link.returncode, 0, link.stderr)
            exe = run([os.path.join(tmp, "linked")], cwd=tmp)
            self.assertEqual((exe.returncode, exe.stdout), (208, "ok\n"))

    def test_reject_artifact(self):
        src = os.path.join(FIXTURES, "reject_global_init.c")
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "bad")
            p = run([QCC, src, "-o", out], cwd=tmp)
            self.assertGreater(p.returncode, 0)
            self.assertEqual(p.stdout, "")
            self.assertTrue(any(LOCATED.match(line)
                                for line in p.stderr.splitlines()), p.stderr)
            self.assertFalse(os.path.exists(out))

    def test_toolchain_failure(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "bad")
            env = dict(os.environ)
            env["PATH"] = "/nonexistent"
            p = run([QCC, src, "-o", out], cwd=tmp, env=env)
            self.assertGreater(p.returncode, 0)
            self.assertEqual(p.stdout, "")
            self.assertIn("cannot run 'qbe'", p.stderr)
            self.assertFalse(os.path.exists(out))

    def test_keep_temps(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmpdir:
            tmpbase = tempfile.mkdtemp(dir=tmpdir)
            with tempfile.TemporaryDirectory() as work:
                out = os.path.join(work, "prog")
                env = dict(os.environ)
                env["TMPDIR"] = tmpbase
                p = run([QCC, "--keep-temps", src, "-o", out], cwd=work,
                        env=env)
                self.assertEqual(p.returncode, 0, p.stderr)
                kept = [n for n in os.listdir(tmpbase)
                        if os.path.isdir(os.path.join(tmpbase, n))]
                self.assertGreaterEqual(len(kept), 1)
                for d in kept:
                    shutil.rmtree(os.path.join(tmpbase, d))
            # ordinary run cleans its temporary directory
            with tempfile.TemporaryDirectory() as work:
                out = os.path.join(work, "prog")
                env = dict(os.environ)
                env["TMPDIR"] = tmpbase
                p = run([QCC, src, "-o", out], cwd=work, env=env)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(os.listdir(tmpbase), [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
