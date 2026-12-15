#!/usr/bin/env python3
"""qcc frontend test harness.

Runs the built `qcc` driver (or the test-only `build/pp_dump` preprocessing
probe) over a fixture written to `case.c` in a temporary directory and checks
both captured streams.

    python3 tools/run_tests.py              # every test
    python3 tools/run_tests.py Frontend.test_lex
"""

import glob
import os
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QCC = os.path.join(REPO, "qcc")
PP_DUMP = os.path.join(REPO, "build", "pp_dump")

TIMEOUT = 5
CASE = "case.c"


def _probe_sources():
    paths = glob.glob(os.path.join(REPO, "src", "*.c"))
    paths += glob.glob(os.path.join(REPO, "include", "qcc", "*.h"))
    paths.append(os.path.join(REPO, "tests", "pp_dump.c"))
    paths.append(os.path.join(REPO, "Makefile"))
    return [p for p in paths if os.path.exists(p)]


def ensure_probe():
    """Build `build/pp_dump` on demand so focused runs do not need `make tests`."""
    newest = max((os.path.getmtime(p) for p in _probe_sources()), default=0.0)
    if os.path.exists(PP_DUMP) and os.path.getmtime(PP_DUMP) >= newest:
        return
    proc = subprocess.run(
        ["make", "-s", "-B", "build/pp_dump"],
        cwd=REPO, capture_output=True, text=True,
    )
    if proc.returncode != 0 or not os.path.exists(PP_DUMP):
        raise RuntimeError(
            "could not build build/pp_dump:\n" + proc.stdout + proc.stderr)


class Frontend(unittest.TestCase):
    def check(self, src, *, out=(), error=None, mode="ast"):
        """Run `src` through the frontend and check both streams.

        `mode="ast"` drives `qcc`; `mode="pp"` drives the test-only
        preprocessing probe and asserts complete output lines.
        `out` is an ordered sequence of substrings (ast) or of complete
        expected lines (pp).  `error` is a `line:column: error: message`
        prefix expected on stderr after `case.c:`.
        """
        if mode == "pp":
            ensure_probe()
            binary = PP_DUMP
        elif mode == "ast":
            binary = QCC
        else:
            self.fail("unknown mode %r" % (mode,))

        if not os.path.exists(binary):
            self.fail("missing driver %s; run `make -B` first" % binary)

        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, CASE)
            with open(path, "w", newline="") as handle:
                handle.write(src if src.endswith("\n") else src + "\n")
            try:
                proc = subprocess.run(
                    [binary, CASE], cwd=tmp, capture_output=True,
                    text=True, timeout=TIMEOUT,
                )
            except subprocess.TimeoutExpired:
                self.fail("driver timed out after %ds" % TIMEOUT)

        stdout, stderr = proc.stdout, proc.stderr

        if error is not None:
            self.assertGreater(
                proc.returncode, 0,
                "expected a positive failure status, got %d\nstdout:\n%s\nstderr:\n%s"
                % (proc.returncode, stdout, stderr))
            self.assertIn("%s:%s" % (CASE, error), stderr)
            if mode == "pp":
                self.assertEqual(
                    stdout, "",
                    "no successful output expected on stdout\nstderr:\n%s" % stderr)
            return

        self.assertEqual(
            proc.returncode, 0,
            "expected status zero, got %d\nstdout:\n%s\nstderr:\n%s"
            % (proc.returncode, stdout, stderr))

        if mode == "pp":
            lines = stdout.splitlines()
            self.assertEqual(
                lines, list(out),
                "preprocessing token sequence mismatch")
            return

        at = 0
        for expected in out:
            found = stdout.find(expected, at)
            self.assertNotEqual(
                found, -1,
                "missing %r after offset %d in stdout:\n%s" % (expected, at, stdout))
            at = found + len(expected)

    def test_lex(self):
        # A trigraph-generated backslash splices line 1 onto line 2 before
        # comments are recognized; the comment between `a` and `b` keeps them
        # apart; `1e+foo` stays one unvalidated pp-number.
        self.check("in??/\nt a/**/b 1e+foo", mode="pp",
                   out=("1:1 ident int", "2:3 ident a",
                        "2:8 ident b", "2:10 number 1e+foo"))
        # The same splice inside a `//` comment swallows the next line.
        self.check("// hide ??/\nstill hidden\nx", mode="pp",
                   out=("3:1 ident x",))
        self.check("/* open", mode="pp",
                   error="1:1: error: unterminated comment")

    def test_macro(self):
        # An object-like macro is replaced at the use site and the replacement
        # is rescanned; `#undef` stops the replacement.
        self.check("#define A B\n#define B 4\nA\n#undef A\nA", mode="pp",
                   out=("3:1 number 4", "5:1 ident A"))
        # Mutual recursion terminates: the name being replaced is disabled
        # while its replacement list is rescanned.
        self.check("#define A B\n#define B A\nA", mode="pp", out=("3:1 ident A",))
        self.check("#define F(x) x\nF(1)", mode="pp",
                   error="1:9: error: unsupported function macro")
        self.check("#include \"x.h\"", mode="pp",
                   error="1:2: error: unsupported directive")


    def test_file(self):
        # A whole `int` translation unit: an object, a prototype and the
        # matching definition, then a second definition.
        self.check("int g; int f(int x); int f(int x){int y=x;return y+1;} int h(void){return 2;}",
                   out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT g", "NODE_PROTOTYPE f",
                        "NODE_FUNCTION f", "NODE_OBJECT y", "NODE_FUNCTION h"))
        # A valid first definition cannot hide a malformed second declaration.
        self.check("int f(void){return 1;}\nint ; garbage", error="2:5: error: expected identifier")
        self.check("int a;\n}", error="2:1: error: expected external declaration")
        self.check("int f(void){", error="2:1: error: expected '}'")

    def test_checked(self):
        # Declarations resolved and expressions checked against the LP64
        # target: types, binding ids and located diagnostics.
        self.check("#define ONE 1\nint f(int x){return x+ONE;} int h(void){return 2;}",
                   out=("NODE_FUNCTION f", "return int", "add int", "load int x",
                        "constant int 1", "NODE_FUNCTION h"))
        # A block object shadows an outer binding with a new id; after the
        # block the original binding is visible again.
        self.check("int f(int x){{int x=2;x=x+1;}return x;}",
                   out=("parameter x #2", "NODE_OBJECT x #3", "load int x #3",
                        "load int x #2"))
        # An identifier produced by a macro reports the use site.
        self.check("#define BAD missing\nint f(void){return BAD;}",
                   error="2:20: error: undeclared")
        self.check("int f(int x);\nint f(void);", error="2:5: error: conflicting")
        # Tentative definitions merge into one binding, a second definition
        # does not.
        self.check("int g; int g; int g=1;",
                   out=("NODE_OBJECT g #1", "NODE_OBJECT g #1", "NODE_OBJECT g #1"))
        self.check("int g=1;\nint g=2;", error="2:5: error: redefinition")
        self.check("int g;",
                   out=("NODE_OBJECT g #1",
                        "int size=4 align=4 linkage=external duration=static",))
        self.check("int f(void){return;}", error="1:13: error: missing return value")
        self.check("int f(void){return f;}", error="1:20: error: incompatible return")
        # A parameter shares the scope of the function body (6.9.1).
        self.check("int f(int x){int x;return x;}", error="1:18: error: redeclaration")
        # Variadic parameter lists are outside this slice: diagnosed, not
        # silently accepted.  Unnamed parameters are allowed only in
        # prototypes, and a trailing comma before ')' is malformed.
        self.check("int f(int x, ...);",
                   error="1:14: error: unsupported variadic parameter list")
        self.check("int f(int x, ...){ return 0; }",
                   error="1:14: error: unsupported variadic parameter list")
        self.check("int f(int){ return 0; }",
                   error="1:7: error: parameter name omitted")
        self.check("int f(int x,);",
                   error="1:13: error: expected parameter declaration")

    def test_smoke(self):
        # The repository smoke fixture, checked for the nested nodes in order.
        with open(os.path.join(REPO, "test.c"), "r", newline="") as handle:
            source = handle.read()
        self.check(source,
                   out=("NODE_TRANSLATION_UNIT", "NODE_FUNCTION main",
                        "NODE_WHILE", "NODE_IF", "NODE_RETURN"))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[1:])
