#!/usr/bin/env python3
"""IR-level checks for every end-to-end fixture.

Compiles each fixture with --dump-ir, verifies the dump is successful and
single-assignment per function, and checks that representative x86-64 lowering
operations are present.
"""

import glob
import os
import re
import subprocess
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
QCC = os.path.join(BUILD, "qcc")
FIXTURES = os.path.join(REPO, "tests", "e2e")
SKIP = {"reject_global_init.c"}
FUNC = re.compile(r"^function\s+.*\$(?P<name>\S+)\(")
INST = re.compile(r"^\t%t(?P<dest>\d+)\s*=")
TEMP = re.compile(r"%t(\d+)")

EXPECT = {
    "x86_bitops.c": [" =w shl ", " =l shr ", " =l sar "],
    "x86_integer_widths.c": [" =w trunc ", " =w ult ",
                             " =l udiv ", " =l urem "],
    "x86_float_va.c": ["vastart", "vaarg", " =d "],
    "x86_abi_calls.c": ["call $", " =d "],
    "x86_pointers.c": [" =l add ", " =l sub "],
    "x86_stack.c": ["alloc", "call $"],
    "x86_globals.c": ["load $.", "call $"],
}


def check_ssa(name, text):
    current = None
    defs = set()
    refs = set()
    blocks = 0
    for number, line in enumerate(text.splitlines(), 1):
        match = FUNC.match(line)
        if match:
            if current is not None:
                assert blocks > 0, (
                    "%s: function %s has no blocks" % (name, current))
                assert refs <= defs, (
                    "%s: function %s references undefined temps %s"
                    % (name, current, sorted(refs - defs)))
            current = match.group("name")
            params = line[line.find("(") + 1:line.rfind(")")].strip()
            if not params:
                count = 0
            else:
                count = len([p for p in params.split(",")
                             if p.strip() and p.strip() != "..."])
            defs = set(range(count))
            refs = set()
            blocks = 0
            continue
        if current is None:
            continue
        if line.startswith("@"):
            blocks += 1
        match = INST.match(line)
        dest = int(match.group("dest")) if match else None
        temps = [int(t) for t in TEMP.findall(line)]
        if dest is not None:
            assert dest not in defs, (
                "%s:%d: duplicate definition %%t%d in %s"
                % (name, number, dest, current))
            assert temps and temps[0] == dest
            defs.add(dest)
            temps = temps[1:]
        refs.update(temps)
    assert current is not None, "%s: no functions in IR dump" % name
    assert blocks > 0, "%s: function %s has no blocks" % (name, current)
    assert refs <= defs, (
        "%s: function %s references undefined temps %s"
        % (name, current, sorted(refs - defs)))


class IR(unittest.TestCase):
    def test_rejects_block_empty_function(self):
        text = (
            "function w $a() {\n"
            "}\n"
            "function w $f(w x) {\n"
            "@entry\n"
            "\tret %t0\n"
            "}\n"
        )
        with self.assertRaises(AssertionError) as ctx:
            check_ssa("empty_function.ir", text)
        self.assertIn("function a has no blocks", str(ctx.exception))
        check_ssa("valid_function.ir", "function w $f(w x) {\n"
                                       "@entry\n"
                                       "\tret %t0\n"
                                       "}\n")

    def test_fixture_ir(self):
        fixtures = sorted(glob.glob(os.path.join(FIXTURES, "*.c")))
        self.assertGreater(len(fixtures), 0)
        for src in fixtures:
            name = os.path.basename(src)
            if name in SKIP:
                continue
            with self.subTest(fixture=name):
                proc = subprocess.run(
                    [QCC, "--dump-ir", src], capture_output=True, text=True,
                    timeout=30)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(proc.stderr, "")
                self.assertIn("function ", proc.stdout)
                check_ssa(name, proc.stdout)
                for needle in EXPECT.get(name, []):
                    self.assertIn(needle, proc.stdout,
                                  "%s missing IR marker %r" % (name, needle))


if __name__ == "__main__":
    unittest.main(verbosity=2)
