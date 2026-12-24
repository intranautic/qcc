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
import re
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
QCC = os.path.join(BUILD, "qcc")
PP_DUMP = os.path.join(BUILD, "build", "pp_dump")

TIMEOUT = 5
CASE = "case.c"

# A rejection must emit exactly one located diagnostic and nothing else on
# stdout; sanitizer output means the driver is not clean even when its exit
# status is positive.
LOCATED_ERROR = re.compile(r"^\S+:\d+:\d+: error: ")
SANITIZER_MARK = re.compile(
    r"(AddressSanitizer|LeakSanitizer|ThreadSanitizer|MemorySanitizer"
    r"|runtime error:|SUMMARY: UndefinedBehaviorSanitizer)")


def _assert_clean_rejection(test, stdout, stderr):
    test.assertEqual(
        stdout, "",
        "expected empty stdout on rejection\nstdout:\n%s\nstderr:\n%s"
        % (stdout, stderr))
    located = [ln for ln in stderr.splitlines() if LOCATED_ERROR.match(ln)]
    test.assertEqual(
        len(located), 1,
        "expected exactly one located error line, got %d\nstderr:\n%s"
        % (len(located), stderr))
    test.assertNotRegex(
        stderr, SANITIZER_MARK,
        "sanitizer output on a rejection\nstderr:\n%s" % stderr)


def _probe_sources():
    paths = glob.glob(os.path.join(REPO, "src", "*.c"))
    paths += glob.glob(os.path.join(REPO, "include", "qcc", "*.h"))
    paths.append(os.path.join(REPO, "tests", "pp_dump.c"))
    paths.append(os.path.join(REPO, "Makefile"))
    return [p for p in paths if os.path.exists(p)]


def ensure_probe():
    """Build `build/pp_dump` on demand so focused runs do not need `make tests`."""
    if "QCC_BUILD_DIR" in os.environ:
        return  # make tests has already built the probes
    newest = max((os.path.getmtime(p) for p in _probe_sources()), default=0.0)
    if os.path.exists(PP_DUMP) and os.path.getmtime(PP_DUMP) >= newest:
        return
    proc = subprocess.run(
        ["make", "-s", "-B", "build/pp_dump"],
        cwd=BUILD, capture_output=True, text=True,
    )
    if proc.returncode != 0 or not os.path.exists(PP_DUMP):
        raise RuntimeError(
            "could not build build/pp_dump:\n" + proc.stdout + proc.stderr)


class Frontend(unittest.TestCase):
    def test_cli_help(self):
        def run(flag=None):
            command = [QCC] + ([flag] if flag else [])
            return subprocess.run(command, capture_output=True, text=True,
                                  timeout=TIMEOUT)

        short_help = run("-h")
        self.assertEqual(short_help.returncode, 0)
        self.assertEqual(short_help.stderr, "")
        help_result = run("--help")
        self.assertEqual(help_result.returncode, 0)
        self.assertEqual(help_result.stderr, "")
        self.assertNotEqual(short_help.stdout, help_result.stdout)
        self.assertEqual(run().stdout, short_help.stdout)
        self.assertEqual(run().returncode, 0)
        for flag in ("-h", "--help", "-j N, --jobs N", "-o FILE",
                     "-c", "-S", "-E", "-I DIR"):
            self.assertRegex(short_help.stdout,
                             r"(?m)^  " + re.escape(flag) + r" +\S")
        for flag in ("-h", "--help", "-j, --jobs N", "--version",
                     "--dump-ast", "-fsyntax-only", "-v", "-save-temps",
                     "--dump-ir", "--keep-temps", "-c", "-S", "-E",
                     "-I DIR", "-o FILE",
                     "-fdiagnostics-show-caret", "-fno-diagnostics-show-caret",
                     "-fdiagnostics-color[=WHEN]", "-fno-diagnostics-color",
                     "--"):
            self.assertRegex(help_result.stdout,
                             r"(?m)^  " + re.escape(flag) + r" +\S")

        invalid = run("--help=x")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertEqual(invalid.stdout, "")
        self.assertEqual(invalid.stderr, help_result.stdout.splitlines(True)[0])

    def test_diagnostics(self):
        """Driver diagnostics show rendered source context by default."""
        def run(src, *flags):
            with tempfile.TemporaryDirectory() as tmp:
                with open(os.path.join(tmp, CASE), "w", newline="") as handle:
                    handle.write(src)
                proc = subprocess.run(
                    [QCC, *flags, CASE], cwd=tmp, capture_output=True,
                    text=True, timeout=TIMEOUT,
                )
            return proc

        # #line changes the reported path and line, while the caret points
        # at the physical source line.
        renamed = '#line 41 "renamed.c"\nint x = ;\n'
        proc = run(renamed, "--dump-ast")
        self.assertGreater(proc.returncode, 0)
        self.assertEqual(proc.stdout, "")
        self.assertEqual(
            proc.stderr,
            "renamed.c:41:9: error: expected expression before ';' token\n"
            "int x = ;\n"
            "        ^\n")

        proc = run(renamed, "--dump-ast", "-fno-diagnostics-show-caret")
        self.assertGreater(proc.returncode, 0)
        self.assertEqual(proc.stdout, "")
        self.assertEqual(
            proc.stderr,
            "renamed.c:41:9: error: expected expression before ';' token\n")

        proc = run(renamed, "--dump-ast", "-fdiagnostics-color=always")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("\x1b[1;31m", proc.stderr)
        self.assertIn("\x1b[0m", proc.stderr)
        self.assertTrue(proc.stderr.endswith("\x1b[0m\n"))

        proc = run(renamed, "--dump-ast", "-fdiagnostics-color=never")
        self.assertGreater(proc.returncode, 0)
        self.assertNotIn("\x1b[", proc.stderr)

        # Preprocessor diagnostics share the same central rendering path.
        proc = run("#error stop here\n", "--dump-ast")
        self.assertGreater(proc.returncode, 0)
        self.assertEqual(proc.stdout, "")
        lines = proc.stderr.splitlines()
        self.assertEqual(lines[0],
                         "case.c:1:2: error: stop here")
        self.assertIn("#error stop here", lines)
        self.assertIn(" ^", lines)

        proc = run("int x;\n", "-fdiagnostics-color=sometimes")
        self.assertEqual(proc.returncode, 2)
        self.assertEqual(proc.stdout, "")
        self.assertIn("usage: qcc", proc.stderr)

        # Expected-token errors name what was found instead.
        proc = run("int f(void) { return 1 }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("expected ';' before '}' token", proc.stderr)
        proc = run("int f(void) { return 1;\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("expected '}' before end of input", proc.stderr)

        # Undeclared identifiers and misspelled members suggest nearby names.
        proc = run("int f(void) { int counter = 0; return contar; }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn(
            "undeclared identifier 'contar'; did you mean 'counter'?",
            proc.stderr)
        proc = run("struct S { int value; }; "
                   "int f(struct S *s) { return s->valeu; }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("no member named 'valeu' in 'struct'; "
                      "did you mean 'value'?", proc.stderr)

        # Call diagnostics name the callee and show expected/actual counts.
        proc = run("int f(int a) { return a; } "
                   "int g(void) { return f(1, 2); }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("too many arguments in function call to 'f': "
                      "expected 1, got 2", proc.stderr)
        proc = run("int f(int a, int b) { return a + b; } "
                   "int g(void) { return f(1); }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("too few arguments in function call to 'f': "
                      "expected 2, got 1", proc.stderr)

        # Conflicting declarations and duplicate switch labels/values point
        # back to the earlier declaration with a located note.
        proc = run("int f(void) { int x = 1; int x = 2; return x; }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("redeclaration of 'x' in the same scope", proc.stderr)
        self.assertIn("note: previous declaration of 'x' was here",
                      proc.stderr)
        proc = run("int f(int x) { switch (x) { case 1: return 1; "
                   "case 1: return 2; } return 0; }\n")
        self.assertGreater(proc.returncode, 0)
        self.assertIn("duplicate case value '1'", proc.stderr)
        self.assertIn("note: previous case value '1' was here", proc.stderr)

    def test_llir(self):
        if "QCC_BUILD_DIR" not in os.environ:
            subprocess.run(["make", "build/test_llir"], cwd=BUILD, check=True)
        probe = subprocess.run(["build/test_llir"], cwd=BUILD, capture_output=True,
                               timeout=TIMEOUT)
        self.assertEqual(probe.stderr, b"")
        self.assertEqual(probe.returncode, 0)
        self.assertEqual(probe.stdout, (
            b"function w $choose() {\n@entry\n\t%t0 =w add 40, 2\n"
            b"\tjnz %t0, @yes, @no\n@yes\n\tret %t0\n@no\n\tjmp @yes\n}\n"
            b"function l $address() {\n@entry\n\t%t0 =l copy 0\n\tret %t0\n}\n"))

    def test_optimize(self):
        if "QCC_BUILD_DIR" not in os.environ:
            subprocess.run(["make", "build/test_optimize"], cwd=BUILD, check=True)
        probe = subprocess.run(["build/test_optimize"], cwd=BUILD,
                               capture_output=True, timeout=TIMEOUT)
        self.assertEqual(probe.stderr, b"")
        self.assertEqual(probe.returncode, 0)

    def check(self, src, *, out=(), error=None, mode="ast", files=None,
              error_in=None, args=()):
        """Run `src` through the frontend and check both streams.

        `mode="ast"` drives `qcc`; `mode="pp"` drives the test-only
        preprocessing probe and asserts complete output lines.
        `out` is an ordered sequence of substrings (ast) or of complete
        expected lines (pp).  `error` is a `line:column: error: message`
        prefix expected on stderr after `case.c:` (or after `error_in`).
        `files` maps auxiliary file names to contents written next to
        `case.c` in the same temporary directory.
        """
        if mode == "pp":
            ensure_probe()
            binary = PP_DUMP
        elif mode == "ast":
            binary = QCC
            args = ("--dump-ast", *args)
        else:
            self.fail("unknown mode %r" % (mode,))

        if not os.path.exists(binary):
            self.fail("missing driver %s; run `make -B` first" % binary)

        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, CASE)
            with open(path, "w", newline="") as handle:
                handle.write(src if src.endswith("\n") else src + "\n")
            for name, text in (files or {}).items():
                dest = os.path.join(tmp, name)
                parent = os.path.dirname(dest)
                if parent:
                    os.makedirs(parent, exist_ok=True)
                with open(dest, "w", newline="") as handle:
                    handle.write(text if text.endswith("\n") else text + "\n")
            try:
                proc = subprocess.run(
                    [binary, *args, CASE], cwd=tmp, capture_output=True,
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
            self.assertIn("%s:%s" % (error_in or CASE, error), stderr)
            if mode == "pp":
                self.assertEqual(
                    stdout, "",
                    "no successful output expected on stdout\nstderr:\n%s" % stderr)
            else:
                _assert_clean_rejection(self, stdout, stderr)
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
        self.check("#define F(x) x\nF(1)", mode="pp", out=("2:1 number 1",))
        self.check("#include \"x.h\"", mode="pp",
                   error="1:2: error: cannot find include file")

    def test_lit(self):
        # Adjacent string literals concatenate at classification (C99
        # 5.1.1.2 phase 7); whitespace, newlines and comments between the
        # pieces do not keep them apart.
        self.check('"a" "b"', mode="pp", out=('1:1 string "ab"',))
        self.check('"a" "b" "c"', mode="pp", out=('1:1 string "abc"',))
        self.check('"a"\n"b"', mode="pp", out=('1:1 string "ab"',))
        # A piece produced by macro expansion joins the same way.
        self.check('#define S "ab"\nS "cd"', mode="pp",
                   out=('2:1 string "abcd"',))
        self.check('"a" /* c */ "b"', mode="pp", out=('1:1 string "ab"',))
        # Anything else between the strings keeps them separate.
        self.check('"a" x "b"', mode="pp",
                   out=('1:1 string "a"', '1:5 ident x', '1:7 string "b"'))
        self.check('"a" \'b\' "c"', mode="pp",
                   out=('1:1 string "a"', "1:5 char 'b'", '1:9 string "c"'))
        # Wide strings concatenate with narrow or wide neighbours.
        self.check('L"a" "b"', mode="pp",
                   out=('1:1 string L"ab"',))
        self.check('"a" L"b"', mode="pp",
                   out=('1:1 string L"ab"',))
        self.check("L'a'", mode="pp",
                   error="1:1: error: unsupported literal form")
        # A UCN or an unrecognized escape is rejected without value folding.
        self.check('"\\u00e9"', mode="pp",
                   error="1:1: error: unsupported literal form")
        self.check('"a\\qb"', mode="pp",
                   error="1:1: error: unsupported literal form")
        self.check('"\\x"', mode="pp",
                   error="1:1: error: unsupported literal form")
        # The supported escapes pass through with their spelling unchanged.
        self.check('"a\\tb\\x41\\101"', mode="pp",
                   out=('1:1 string "a\\tb\\x41\\101"',))
        self.check("'\\n'", mode="pp", out=("1:1 char '\\n'",))

    def test_fn(self):
        # Function-like macro expansion (C99 6.10.3): arguments are
        # collected between balanced parentheses, fully expanded before
        # substitution unless they are operands of # or ##, and the
        # substituted list is rescanned with the invoking name disabled.
        self.check("#define G(x) x\n#define F(x) G(x)\nF(1)", mode="pp",
                   out=("3:1 number 1",))
        # Prescan: a plainly substituted argument is expanded first, a
        # stringized one keeps its unexpanded spelling (6.10.3.1).
        self.check("#define A 1\n#define G(x) x\n#define S(x) #x\nG(A)\nS(A)",
                   mode="pp", out=("4:1 number 1", '5:1 string "A"'))
        # Stringizing escapes inner quotes and backslashes, collapses each
        # interior gap to one space and drops leading/trailing space
        # (6.10.3.2).
        self.check("#define S(x) #x\nS(a \"b\"  c)", mode="pp",
                   out=('2:1 string "a \\"b\\" c"',))
        self.check("#define S(x) #x\nS(\"a\\\"b\")", mode="pp",
                   out=('2:1 string "\\"a\\\\\\"b\\""',))
        # Paste: the last token of the left operand and the first token of
        # the right operand become one token; an empty side is deleted; a
        # paste that does not form one preprocessing token is diagnosed at
        # the ## of the definition (6.10.3.3).
        self.check("#define CAT(a,b) a##b\nCAT(x,1)", mode="pp",
                   out=("2:1 ident x1",))
        self.check("#define H(a,b) a##b\nH(1 2,3)", mode="pp",
                   out=("2:1 number 1", "2:1 number 23"))
        self.check("#define CAT(a,b) a##b\nCAT(,y)\nCAT(x,)", mode="pp",
                   out=("2:1 ident y", "3:1 ident x"))
        self.check("#define CAT(a,b) a##b\nCAT(x,+)", mode="pp",
                   error="1:19: error: macro paste does not form a valid preprocessing token")
        # Arguments are collected across logical lines, commas at depth one
        # separate them and an argument may be empty (6.10.3p10).
        self.check("#define F(a,b) a b\nF(1,\n2)", mode="pp",
                   out=("2:1 number 1", "2:1 number 2"))
        self.check("#define F(a,b) a b\nF(,)", mode="pp", out=())
        self.check("#define F(a,b) a b\nF(1)", mode="pp",
                   error="2:1: error: missing macro argument")
        self.check("#define F(a,b) a b\nF(1,2,3)", mode="pp",
                   error="2:1: error: surplus macro argument")
        self.check("#define F(a,b) a b\nF(1", mode="pp",
                   error="2:1: error: unterminated macro invocation")
        self.check("#define Z() z\nZ()", mode="pp", out=("2:1 ident z",))
        self.check("#define Z() z\nZ(x)", mode="pp",
                   error="2:1: error: surplus macro argument")
        # A recursive reference terminates: the invoked name is disabled
        # while the substituted replacement is rescanned (6.10.3.4).
        self.check("#define F(x) F(x)\nF(1)", mode="pp",
                   out=("2:1 ident F", "2:1 punct (", "2:1 number 1",
                        "2:1 punct )"))
        self.check("#define F(x) x\nF(F(1))", mode="pp",
                   out=("2:1 number 1",))
        # An identical redefinition is allowed; any change to the parameter
        # list or the replacement is diagnosed, and a malformed second
        # definition is diagnosed even when a valid first one exists
        # (6.10.3p2, 6.10.3p6).
        self.check("#define F(x) x\n#define F(x) x\nF(1)", mode="pp",
                   out=("3:1 number 1",))
        self.check("#define F(x) x\n#define F(x) y", mode="pp",
                   error="2:9: error: macro redefined with a different replacement list")
        self.check("#define F(x) x\n#define F(y) x", mode="pp",
                   error="2:9: error: macro redefined with a different replacement list")
        self.check("#define M 1\n#define M(x) x", mode="pp",
                   error="2:9: error: macro redefined with a different replacement list")
        self.check("#define F(x) x\n#define F(x,x) x", mode="pp",
                   error="2:13: error: duplicate macro parameter")
        self.check("#define F(x) x\n#define F(...) x", mode="pp",
                   error="2:9: error: macro redefined with a different replacement list")
        # A malformed definition is diagnosed on its own, too.
        self.check("#define F(x,x) x", mode="pp",
                   error="1:13: error: duplicate macro parameter")
        self.check("#define F(x,...) x\nF(1)",
                   mode="pp", out=("2:1 number 1",))
        self.check("#define F(1) x", mode="pp",
                   error="1:11: error: invalid macro parameter")
        self.check("#define F(x) #y", mode="pp",
                   error="1:14: error: '#' is not followed by a macro parameter")
        self.check("#define F(x) x##", mode="pp",
                   error="1:15: error: ## at the start or end of a replacement list")
        # A chain of distinct macro names nests one frame each; crossing
        # the cap is a located error instead of unbounded recursion. The
        # too-deep token is a primed replacement copy, so the error is
        # reported at the chain's use site (601:1, the A1 invocation).
        chain = "\n".join("#define A%d A%d" % (k, k + 1)
                         for k in range(1, 601)) + "\nA1"
        self.check(chain, mode="pp",
                   error="601:1: error: macro expansion too deep")
        # An identifier produced by a function-like macro reports the use
        # site.
        self.check("#define BAD(x) x\nint f(void){return BAD(missing);}",
                   error="2:20: error: undeclared")

    def test_cond(self):
        # Conditional groups (C99 6.10.1): only the live arm is kept.
        self.check("#if 1\nkept\n#else\ndropped\n#endif\nafter", mode="pp",
                   out=("2:1 ident kept", "6:1 ident after"))
        # #ifdef and #ifndef test definedness (6.10.1p3).
        self.check("#define M\n#ifdef M\none\n#else\ntwo\n#endif", mode="pp",
                   out=("3:1 ident one",))
        self.check("#define M\n#ifndef M\none\n#else\ntwo\n#endif", mode="pp",
                   out=("5:1 ident two",))
        # Nesting: an inner group only matters inside a live outer arm,
        # and a group opened inside a skipped arm is never entered.
        self.check("#if 1\n#if 0\na\n#else\nb\n#endif\n#else\nc\n#endif",
                   mode="pp", out=("5:1 ident b",))
        self.check("#if 0\n#if 1\nx\n#endif\ny\n#endif\nz", mode="pp",
                   out=("7:1 ident z",))
        # A skipped group neither defines nor expands (6.10.1p6); its
        # #error and #pragma lines are dropped or ignored as well.
        self.check("#if 0\n#define HIDDEN 9\nHIDDEN\n#endif\nHIDDEN", mode="pp",
                   out=("5:1 ident HIDDEN",))
        self.check("#if 0\n#error not reported\n#endif\nok", mode="pp",
                   out=("4:1 ident ok",))
        self.check("#if 0\n#pragma ignored too\n#endif\nx", mode="pp",
                   out=("4:1 ident x",))
        # #elif chains: the first live arm wins; an arm after a live one
        # is not evaluated, an evaluated one may still fail.
        self.check("#if 0\na\n#elif 1\nb\n#elif 1\nc\n#else\nd\n#endif",
                   mode="pp", out=("4:1 ident b",))
        self.check("#if 1\na\n#elif 1/0\nb\n#endif", mode="pp",
                   out=("2:1 ident a",))
        self.check("#if 0\n#elif 1/0\n#endif",
                   error="2:8: error: division by zero in controlling expression")
        # `defined` in both spellings, with the operand protected from
        # expansion; other identifiers evaluate to 0 (6.10.1p4).
        self.check("#define M\n#if defined M\nyes\n#endif\n"
                   "#if defined(M)\nalso\n#endif\n"
                   "#if defined(M) && !defined(N)\nboth\n#endif",
                   mode="pp", out=("3:1 ident yes", "6:1 ident also",
                                   "9:1 ident both"))
        self.check("#if UNDEFINED\nno\n#endif\n#if !UNDEFINED\nyes\n#endif",
                   mode="pp", out=("5:1 ident yes",))
        self.check("#if defined +",
                   error="1:5: error: operator 'defined' requires an identifier")
        # Macro names expand inside the controlling expression.
        self.check("#define N 2\n#if N + N == 4\nok\n#endif", mode="pp",
                   out=("3:1 ident ok",))
        # LP64 arithmetic: unsigned comparison, precedence, shifts, bases.
        self.check("#if -1 < 0u\nu\n#else\ns\n#endif", mode="pp",
                   out=("4:1 ident s",))
        self.check("#if 1 ? 7 : 9 == 9\nq\n#endif", mode="pp",
                   out=("2:1 ident q",))
        self.check("#if (1 << 40) > 0\nsh\n#endif", mode="pp",
                   out=("2:1 ident sh",))
        self.check("#if 0x10 == 16 && 010 == 8 && 10L == 10UL\nmix\n#endif",
                   mode="pp", out=("2:1 ident mix",))
        # Malformed controlling expressions are located errors.
        self.check("#if", error="1:2: error: missing controlling expression")
        self.check("#if 1 2",
                   error="1:7: error: trailing tokens in controlling expression")
        self.check("#if 1.5",
                   error="1:5: error: floating constant in controlling expression")
        # Character constants are integer values in controlling expressions.
        self.check("#if 'a' == 97 && '\\n' == 10 && L'\\0' == 0\nyes\n#endif",
                   mode="pp", out=("2:1 ident yes",))
        self.check("#if 1/0",
                   error="1:6: error: division by zero in controlling expression")
        # Groups must close; #else/#elif have structural rules.
        self.check("#if 1\nkept", error="1:2: error: unterminated #if group")
        self.check("#endif", error="1:2: error: #endif without #if")
        self.check("#if 1\n#else\n#else\n#endif", error="3:2: error: duplicate #else")
        self.check("#if 1\n#else\n#elif 1\n#endif", error="3:2: error: #elif after #else")
        # #error reports the operand spellings (6.10.4p3).
        self.check("#error unsupported config",
                   error="1:2: error: unsupported config")
        # #pragma is accepted and ignored (6.10.6).
        self.check("#pragma once\nx", mode="pp", out=("2:1 ident x",))
        # #line adjusts the line (and file name when given) reported for
        # later tokens of the current file (6.10.4).
        self.check("#line 100\nint f(void){return;}",
                   error="100:13: error: missing return value")
        self.check("#line 0", error="1:7: error: invalid line number in #line")
        self.check("#line 100 x", error="1:11: error: extra tokens in #line")
        if not os.path.exists(QCC):
            self.fail("missing driver %s; run `make -B` first" % QCC)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, CASE)
            with open(path, "w", newline="") as handle:
                handle.write('#line 5 "renamed.c"\nint ;\n')
            proc = subprocess.run([QCC, "-fsyntax-only", CASE], cwd=tmp, capture_output=True,
                                  text=True, timeout=TIMEOUT)
        self.assertGreater(proc.returncode, 0)
        self.assertIn("renamed.c:5:5: error: expected identifier", proc.stderr)
        _assert_clean_rejection(self, proc.stdout, proc.stderr)
        # The predefined names are reserved (6.10.8p3).
        self.check("#define __LINE__ 5",
                   error="1:9: error: cannot define or undef a predefined macro")
        self.check("#undef __FILE__",
                   error="1:8: error: cannot define or undef a predefined macro")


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
                   out=("NODE_TRANSLATION_UNIT", "NODE_PROTOTYPE f",
                        "NODE_OBJECT x"))
        self.check("int f(int x, ...){ return 0; }",
                   out=("NODE_TRANSLATION_UNIT", "NODE_FUNCTION f",
                        "NODE_OBJECT x", "NODE_RETURN"))
        self.check("int f(int){ return 0; }",
                   error="1:7: error: parameter name omitted")
        self.check("int f(int x,);",
                   error="1:13: error: expected parameter declaration")

    def test_inc(self):
        # Quoted includes splice the preprocessed header in place of the
        # directive line; the spliced tokens report the header's positions.
        self.check('#include "a.h"\n#include "b.h"',
                   mode="pp", files={"a.h": "int a;", "b.h": "int b;"},
                   out=("1:1 ident int", "1:5 ident a", "1:6 punct ;",
                        "1:1 ident int", "1:5 ident b", "1:6 punct ;"))
        # An include guard suppresses the second inclusion.
        guard = "#ifndef G\n#define G\nint g;\n#endif"
        self.check('#include "g.h"\n#include "g.h"',
                   mode="pp", files={"g.h": guard},
                   out=("3:1 ident int", "3:5 ident g", "3:6 punct ;"))
        # Without a guard, deliberate re-inclusion repeats the content.
        self.check('#include "u.h"\n#include "u.h"',
                   mode="pp", files={"u.h": "int u;"},
                   out=("1:1 ident int", "1:5 ident u", "1:6 punct ;",
                        "1:1 ident int", "1:5 ident u", "1:6 punct ;"))
        # A missing header is diagnosed at the directive.
        self.check('#include "no.h"', mode="pp",
                   error="1:2: error: cannot find include file")
        # Angled includes need search paths; the standalone probe has none.
        self.check("#include <stdio.h>", mode="pp",
                   error="1:2: error: cannot find include file")
        # A self-including header runs into the nesting cap; the diagnostic
        # sits at the deepest frame's directive, inside the header.
        self.check('#include "loop.h"', mode="pp",
                   files={"loop.h": '#include "loop.h"'},
                   error="1:2: error: include nesting too deep",
                   error_in="loop.h")
        # A diagnostic inside a header reports the header's own path.
        self.check('#include "a.h"', mode="pp",
                   files={"a.h": "#error boom"},
                   error="1:2: error: boom", error_in="a.h")
        # __LINE__ and __FILE__ track the use site across the splice.
        self.check('__LINE__\n#include "a.h"\n__LINE__\n__FILE__',
                   mode="pp", files={"a.h": "__FILE__"},
                   out=("1:1 number 1", '1:1 string "a.h"',
                        "3:1 number 3", '4:1 string "case.c"'))
        # Macro state flows through headers in both directions.
        self.check('#define M 7\n#include "a.h"\nM',
                   mode="pp", files={"a.h": "M\n#define N 8\nN"},
                   out=("1:1 number 7", "3:1 number 8", "3:1 number 7"))
        # The fixed-value predefined names (6.10.8p1).
        self.check("__STDC__\n__STDC_VERSION__\n__STDC_HOSTED__", mode="pp",
                   out=("1:1 number 1", "2:1 number 199901L", "3:1 number 1"))
        self.check("int f(void){return __STDC__;}", out=("NODE_FUNCTION",))
        # A function defined in a header parses through the spliced stream.
        self.check('#include "f.h"\nint main(void){return 0;}',
                   mode="ast", files={"f.h": "int f(void){return 1;}"},
                   out=("NODE_FUNCTION f", "NODE_FUNCTION main"))
        # __DATE__ and __TIME__ assert shape, not value; phase 7
        # concatenates the two adjacent strings across the newline.
        ensure_probe()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, CASE)
            with open(path, "w", newline="") as handle:
                handle.write("__DATE__\n__TIME__\n")
            proc = subprocess.run(
                [PP_DUMP, CASE], cwd=tmp, capture_output=True,
                text=True, timeout=TIMEOUT,
            )
        self.assertEqual(
            proc.returncode, 0,
            "expected status zero\nstdout:\n%s\nstderr:\n%s"
            % (proc.stdout, proc.stderr))
        lines = proc.stdout.splitlines()
        self.assertEqual(len(lines), 1, proc.stdout)
        self.assertRegex(
            lines[0],
            r'^1:1 string "[A-Z][a-z][a-z] .. [0-9]{4}[0-9]{2}:[0-9]{2}:[0-9]{2}"$')

    def test_include_path(self):
        # A quoted include resolves next to the including source first.
        self.check('#include "local.h"\nint main(void) { return F; }',
                   files={"local.h": "#define F 1"},
                   out=("NODE_CONST 1",))
        # An angled include resolves through a single -I directory.
        self.check('#include <hdr.h>\nint main(void) { return V; }',
                   files={"inc/hdr.h": "#define V 2"},
                   args=("-I", "inc"), out=("NODE_CONST 2",))
        # Repeated -I directories are searched in command-line order.
        self.check('#include <pick.h>\nint main(void) { return PICK; }',
                   files={"one/pick.h": "#define PICK 1",
                          "two/pick.h": "#define PICK 2"},
                   args=("-I", "one", "-I", "two"), out=("NODE_CONST 1",))
        self.check('#include <pick.h>\nint main(void) { return PICK; }',
                   files={"one/pick.h": "#define PICK 1",
                          "two/pick.h": "#define PICK 2"},
                   args=("-I", "two", "-I", "one"), out=("NODE_CONST 2",))
        # A quoted include falls back from the source directory to -I.
        self.check('#include "fallback.h"\nint main(void) { return B; }',
                   files={"inc/fallback.h": "#define B 3"},
                   args=("-I", "inc"), out=("NODE_CONST 3",))
        # Default system include directories resolve an angled system header.
        self.check('#include <iso646.h>\nint main(void) { return 0; }',
                   out=("NODE_FUNCTION main",))
        # Missing headers reject with a located error and zero stdout.
        self.check('#include <qcc_definitely_missing.h>\nint main(void) { return 0; }',
                   error="1:2: error: cannot find include file")
        self.check('#include "qcc_missing_quoted.h"\nint main(void) { return 0; }',
                   error="1:2: error: cannot find include file")
        # An empty -I entry is not a valid search directory.
        self.check('#include <local.h>\nint main(void) { return 0; }',
                   files={"local.h": "#define LOCAL 1"},
                   args=("-I", ""),
                   error="1:2: error: cannot find include file")
        # Compare success and rejection behavior against gcc.
        with tempfile.TemporaryDirectory() as tmp:
            os.makedirs(os.path.join(tmp, "inc"))
            with open(os.path.join(tmp, "inc", "h.h"), "w") as f:
                f.write("#define VALUE 9\n")
            with open(os.path.join(tmp, "case.c"), "w") as f:
                f.write('#include <h.h>\nint main(void) { return VALUE; }\n')
            gcc = subprocess.run(
                ["gcc", "-std=c99", "-fsyntax-only", "-I", "inc", "case.c"],
                cwd=tmp, capture_output=True, text=True, timeout=TIMEOUT)
            self.assertEqual(gcc.returncode, 0, gcc.stderr)
            qcc = subprocess.run(
                [QCC, "--dump-ast", "-Iinc", "case.c"], cwd=tmp,
                capture_output=True, text=True, timeout=TIMEOUT)
            self.assertEqual(qcc.returncode, 0, qcc.stderr)
            self.assertEqual(qcc.stderr, "")
            self.assertIn("NODE_CONST 9", qcc.stdout)
            with open(os.path.join(tmp, "bad.c"), "w") as f:
                f.write('#include <missing_for_gcc.h>\nint main(void) { return 0; }\n')
            gcc_bad = subprocess.run(
                ["gcc", "-std=c99", "-fsyntax-only", "bad.c"],
                cwd=tmp, capture_output=True, text=True, timeout=TIMEOUT)
            qcc_bad = subprocess.run(
                [QCC, "-fsyntax-only", "bad.c"], cwd=tmp, capture_output=True, text=True,
                timeout=TIMEOUT)
            self.assertNotEqual(gcc_bad.returncode, 0)
            _assert_clean_rejection(self, qcc_bad.stdout, qcc_bad.stderr)
            self.assertGreater(qcc_bad.returncode, 0)

    def test_pass2_regressions(self):
        # Pass-2 remediation fixtures: one per defect cluster the oracle gate
        # blocked on.  Each case reproduced a crash or a silent wrong
        # behavior before the fix.

        # A1: a literal error after an absorbed concat pair must stay a
        # clean located diagnostic, not a double free.
        self.check('int x;\n"a" "b"\n"c\\q"', mode="ast",
                   error="3:1: error: unsupported literal form")

        # A2/B1/B2: #line state is per-Source.  __LINE__ reports the
        # presumed line (6.10.4p4) ...
        self.check("#line 100\nint x = __LINE__;", mode="pp",
                   out=("100:1 ident int", "100:5 ident x",
                        "100:7 punct =", "100:9 number 100",
                        "100:17 punct ;"))
        # ... and a #line rename is the presumed file of __FILE__ (6.10.4p3).
        self.check('#line 5 "renamed.c"\n__FILE__', mode="pp",
                   out=('5:1 string "renamed.c"',))
        # A header never inherits the includer's line delta: its first
        # logical line is its own line 1.
        self.check('#line 100\n#include "hm.h"\nint q = missing;',
                   mode="ast", files={"hm.h": "int z = missing2;"},
                   error="1:9: error: undeclared identifier 'missing2'",
                   error_in="hm.h")

        # B3: predefined names count as defined for #ifdef/#ifndef/defined
        # (6.10.8), so the true arm is taken.
        self.check("#ifdef __LINE__\nint a;\n#else\nint b;\n#endif",
                   out=("NODE_OBJECT a",))
        self.check("#if defined(__STDC__)\nint a;\n#else\nint b;\n#endif",
                   out=("NODE_OBJECT a",))
        self.check("#if defined(__STDC_VERSION__)\nint a;\n#else\nint b;\n#endif",
                   out=("NODE_OBJECT a",))

        # B4: a skipped group does not evaluate its controlling
        # expressions (6.10.1p6), nested or not.
        self.check("#if 0\n#if 1 / 0\n#endif\n#endif\nint ok;",
                   out=("NODE_OBJECT ok",))

        # C1: ## pastes in an object-like replacement list (6.10.3.3);
        # ## at an edge is diagnosed at the definition.
        self.check("#define CAT a ## b\nint CAT;",
                   out=("NODE_OBJECT ab",))
        self.check("#define BAD a ##\nint x;",
                   error="1:15: error: ## at the start or end of a replacement list")

        # C2: an empty argument beside ## is a placemarker that deletes
        # the paste (6.10.3.3p3): `a b` is invalid C, `int y` declares y.
        self.check("#define F(x) a x ## b\nint F();",
                   error="2:5: error: expected ';'")
        self.check("#define F(x) int x ## y\nF();",
                   out=("NODE_OBJECT y",))

        # D: diagnostics on header-spliced constructs report the header's
        # own path (token or synthesized-node provenance), never the
        # includer's.
        self.check('#include "h1.h"', mode="ast",
                   files={"h1.h": "int f(void){ return missing; }"},
                   error="1:21: error: undeclared identifier 'missing'",
                   error_in="h1.h")
        self.check('#include "h4.h"', mode="ast",
                   files={"h4.h": "int f(void){ return; }"},
                   error="1:14: error: missing return value in a function returning 'int'",
                   error_in="h4.h")
        self.check('#include "h3.h"', mode="ast",
                   files={"h3.h": "int f(void){ return 0;\n"},
                   error="2:1: error: expected '}'", error_in="h3.h")

        # E: extra tokens after a directive operand are rejected.
        self.check('#include "x.h" trailing junk', mode="pp",
                   files={"x.h": "int x;"},
                   error="1:16: error: extra tokens after #include")
        self.check("#if 1\n#endif junk", mode="pp",
                   error="2:8: error: extra tokens after #endif")

        # Gate attempt 2, blocker 1: a paste chain whose left operands are
        # placemarkers keeps the placemarker (6.10.3.3p3).  `x ## y ## z`
        # with both arguments empty expands to `z` (crashed before).
        self.check("#define F(x,y) x ## y ## z\nint F(,);",
                   out=("NODE_OBJECT z",))
        # With a real token to the left, each placemarker deletes only
        # its own paste: `1 x ## y ## 2` expands to `1 2`, invalid C.
        self.check("#define G(x,y) 1 x ## y ## 2\nint a = G(,);",
                   error="2:9: error: expected ';'")

        # Gate attempt 2, blocker 2: __LINE__/__FILE__ inside a macro
        # replacement resolve at the use site, not the definition
        # (6.10.3.4, 6.10.4p3-4).
        self.check("#define L __LINE__\nint x = L;", mode="pp",
                   out=("2:1 ident int", "2:5 ident x", "2:7 punct =",
                        "2:9 number 2", "2:10 punct ;"))
        self.check("#line 100\n#define L __LINE__\nint x = L;", mode="pp",
                   out=("101:1 ident int", "101:5 ident x", "101:7 punct =",
                        "101:9 number 101", "101:10 punct ;"))
        # A function-like macro's replacement __LINE__ is the call site;
        # argument tokens keep their own positions.
        self.check("#define M(a) a + __LINE__\nint y = M(1);",
                   out=("NODE_BINARY + add int",
                        "NODE_CONST 1 constant int 1",
                        "NODE_CONST 2 constant int 2"))
        # A macro defined in a header reports the file it is used in.
        self.check('#include "fh2.h"\nint x = F;', mode="pp",
                   files={"fh2.h": "#define F __FILE__"},
                   out=('2:1 ident int', '2:5 ident x', '2:7 punct =',
                        '2:9 string "case.c"', '2:10 punct ;'))
        # Header-defined __LINE__ macro: the value follows the use site,
        # inside the header and in the includer alike.
        self.check('#include "wh.h"\nint c = L;',
                   files={"wh.h": "#define L __LINE__\nint a = L;\nint b = __LINE__;"},
                   out=("NODE_CONST 2 constant int 2",
                        "NODE_CONST 3 constant int 3",
                        "NODE_CONST 2 constant int 2"))
        # Gate attempt 3, blocker: a predefined name used as a macro
        # argument that originates from an enclosing macro's replacement
        # list resolves at the invocation use site (6.10.3.4), not at the
        # definition of the enclosing macro.
        self.check('#define M(x) x\n#define OUT M(__LINE__)\nint y = OUT;',
                   mode="pp",
                   out=('3:1 ident int', '3:5 ident y', '3:7 punct =',
                        '3:9 number 3', '3:12 punct ;'))
        self.check('#include "ffh.h"\nint y = OUT;', mode="pp",
                   files={"ffh.h": "#define M(x) x\n#define OUT M(__FILE__)"},
                   out=('2:1 ident int', '2:5 ident y', '2:7 punct =',
                        '2:9 string "case.c"', '2:12 punct ;'))
        self.check('#define M(x) x\n#define OUT M(__LINE__)\n'
                   '#if OUT == 3\nint ok;\n#else\n#error wrong line\n#endif',
                   out=("NODE_OBJECT ok",))

    def test_spec(self):
        # Multi-token declaration specifiers (6.7.2) combine into one type;
        # the derived spec type is recorded on the node and every size and
        # rank comes from the LP64 profile.
        self.check("long long x;",
                   out=("NODE_OBJECT x",
                        "long long size=8 align=8 linkage=external duration=static"))
        self.check("unsigned long long x = 18446744073709551615ULL;",
                   out=("NODE_OBJECT x",
                        "unsigned long long size=8 align=8 linkage=external",
                        "constant unsigned long long 18446744073709551615ULL"))
        self.check("unsigned int u; signed char c; short s;",
                   out=("NODE_OBJECT u", "unsigned int size=4 align=4",
                        "NODE_OBJECT c", "char size=1 align=1",
                        "NODE_OBJECT s", "short size=2 align=2"))
        # The sequence is order-free and `int` may join the other words.
        self.check("long int long x;", out=("long long size=8",))
        self.check("unsigned long long int x;",
                   out=("unsigned long long size=8",))
        # One spec sequence, several declarators.
        self.check("long long a, b;", out=("NODE_OBJECT a", "NODE_OBJECT b"))
        # Sign and kind survive into the function model: the return type,
        # the parameter types and the body check all use the recorded type.
        self.check("long long f(long long n){return n;}",
                   out=("NODE_FUNCTION f", "function long long params=1",
                        "parameter n #2", "return long long",
                        "load long long n #2"))
        self.check("unsigned long long g(unsigned long long v){return v;}",
                   out=("NODE_FUNCTION g",
                        "function unsigned long long params=1",
                        "parameter v #2", "return unsigned long long",
                        "load unsigned long long v #2"))
        # Integer constants fit {int, long, long long} on LP64
        # (6.4.4.1p5): first fit wins, so the LLONG_MAX decimal takes long.
        self.check("long long m = 9223372036854775807;",
                   out=("constant long 9223372036854775807",))
        self.check("unsigned long long h = 0xFFFFFFFFFFFFFFFF;",
                   out=("constant unsigned long 0xFFFFFFFFFFFFFFFF",))
        self.check("unsigned long a = 0u; long b = 1L; "
                   "unsigned long c = 1ul; unsigned long long d = 1ULL;",
                   out=("NODE_OBJECT a", "NODE_OBJECT b", "NODE_OBJECT c",
                        "NODE_OBJECT d"))
        # The parked rejection of the suffixed predefined
        # __STDC_VERSION__ is gone; test_inc still asserts the pp spelling.
        self.check("int f(void){return __STDC_VERSION__;}",
                   out=("NODE_FUNCTION f", "return int",
                        "constant long 199901L"))
        # Tentative definitions merge per the recorded type.
        self.check("long long g; long long g; long long g = 1LL;",
                   out=("NODE_OBJECT g #1", "NODE_OBJECT g #1",
                        "NODE_OBJECT g #1", "constant long long 1LL"))
        # Invalid combinations are located at the specifier that completes
        # the violation (6.7.2).
        self.check("int void x;",
                   error="1:5: error: two or more data types in declaration specifiers")
        self.check("void int x;",
                   error="1:6: error: two or more data types in declaration specifiers")
        self.check("long char x;",
                   error="1:6: error: two or more data types in declaration specifiers")
        self.check("float int x;",
                   error="1:7: error: two or more data types in declaration specifiers")
        self.check("int int x;",
                   error="1:5: error: two or more data types in declaration specifiers")
        self.check("long long long x;",
                   error="1:11: error: too many 'long' specifiers")
        self.check("int f(long long long x){return 0;}",
                   error="1:17: error: too many 'long' specifiers")
        self.check("signed unsigned int x;",
                   error="1:8: error: both 'signed' and 'unsigned' in declaration specifiers")
        # Constants outside every candidate list of the target.
        self.check("long long x = 18446744073709551615;",
                   error="1:15: error: integer constant '18446744073709551615' "
                         "does not fit any integer type of this target")
        self.check("long long x = 18446744073709551616;",
                   error="1:15: error: integer constant '18446744073709551616' "
                         "is too large for its type")
        self.check("int x = 0x1g;",
                   error="1:9: error: malformed integer constant '0x1g'")
        # Floating and void specifiers classify but stay outside the
        # checked slice; the diagnostic names the derived type.
        self.check("long double d;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT d"))
        self.check("float f;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT f"))
        self.check("void x;",
                   error="1:1: error: unsupported declaration specifier 'void'")
        self.check("int f(float x);", out=("NODE_TRANSLATION_UNIT", "NODE_PROTOTYPE f"))
        # Merge and conflict rules follow the recorded types.
        self.check("int g;\nlong g;",
                   error="2:6: error: conflicting types for 'g'")
        # Only the C99 6.4.4.1p5 suffix set parses; repeated letters or
        # arbitrary orders are malformed constants.
        self.check("int x = 1lul;",
                   error="1:9: error: malformed integer constant '1lul'")
        # A doubled `l` must stay in one case: 6.4.4.1p5 allows `ll` or
        # `LL`, never a mix, while single letters stay case-insensitive.
        self.check("int x = 1lL;",
                   error="1:9: error: malformed integer constant '1lL'")
        self.check("int x = 1Ll;",
                   error="1:9: error: malformed integer constant '1Ll'")
        self.check("int x = 1uLl;",
                   error="1:9: error: malformed integer constant '1uLl'")
        self.check("int x = 1UlL;",
                   error="1:9: error: malformed integer constant '1UlL'")
        self.check("int x = 1lLu;",
                   error="1:9: error: malformed integer constant '1lLu'")
        self.check("int x = 1LL; int y = 1ll;",
                   out=("NODE_CONST 1LL constant long long 1LL",
                        "NODE_CONST 1ll constant long long 1ll"))
        self.check("int x = 1uLL; int y = 1llu;",
                   out=("NODE_CONST 1uLL constant unsigned long long 1uLL",
                        "NODE_CONST 1llu constant unsigned long long 1llu"))
        self.check("int x = 1ULL; int y = 1LLU;",
                   out=("NODE_CONST 1ULL constant unsigned long long 1ULL",
                        "NODE_CONST 1LLU constant unsigned long long 1LLU"))

    def test_decl(self):
        # Task 10: pointer declarator chains, storage classes (6.2.2) and
        # the has_prototype bit separating `f()` from `f(void)`.
        # A declarator is a plain `*` chain: chains of any depth record a
        # pointer type; the base still has to be in the checked slice.
        self.check("char *s;",
                   out=("NODE_OBJECT s #1",
                        "pointer size=8 align=8 linkage=external duration=static"))
        self.check("char **p;",
                   out=("NODE_OBJECT p #1", "pointer size=8 align=8"))
        self.check("void *v;",
                   out=("NODE_OBJECT v #1",
                        "pointer size=8 align=8 linkage=external duration=static"))
        # Pointer parameters and returns ride the same chain rule.
        self.check("int f(char *s){return 0;}",
                   out=("NODE_FUNCTION f #1 function int params=1",
                        "parameter s #2", "return int"))
        # `int *f(void);` declares a function returning a pointer, not a
        # pointer to a function: the dump shows the function with a
        # pointer return type.
        self.check("int *f(void);",
                   out=("NODE_PROTOTYPE f #1",
                        "function pointer params=0 linkage=external duration=static"))
        # Assigning between identical pointer chains is plain movement;
        # compound operators stay in the integer slice.
        self.check("int main(void){char *p; char *q; p = q; return 0;}",
                   out=("NODE_OBJECT p #2", "NODE_OBJECT q #3",
                        "NODE_ASSIGN = assign pointer",
                        "lvalue pointer p #2", "load pointer q #3"))
        # Storage classes at file scope (6.2.2): `static` gives internal
        # linkage, `extern` after `static` keeps it, and a second `static`
        # merges like a tentative definition.
        self.check("static int x;",
                   out=("NODE_OBJECT x #1",
                        "int size=4 align=4 linkage=internal duration=static"))
        self.check("static int x;\nstatic int x;",
                   out=("NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static",
                        "NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static"))
        self.check("static int x;\nextern int x;",
                   out=("NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static",
                        "NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static"))
        # A function declared without a storage class behaves as `extern`
        # (6.2.2p5), so plain redeclarations follow a prior `static`.
        self.check("static int f(void);\nint f(void);\nint f(void){return 0;}",
                   out=("NODE_PROTOTYPE f #1 function int params=0 linkage=internal duration=static",
                        "NODE_PROTOTYPE f #1 function int params=0 linkage=internal duration=static",
                        "NODE_FUNCTION f #1 function int params=0 linkage=internal duration=static"))
        # Block scope: `static` keeps static duration with no linkage and
        # `extern` refers to the file-scope binding.
        self.check("int main(void){static int x; return 0;}",
                   out=("NODE_OBJECT x #2",
                        "int size=4 align=4 linkage=none duration=static"))
        self.check("int main(void){extern int x; return 0;}",
                   out=("NODE_OBJECT x #2",
                        "int size=4 align=4 linkage=external duration=static"))
        # A block-scope `extern` resolves against outer visible bindings
        # (6.2.2p4): it reuses the file-scope symbol and inherits its
        # linkage, and compatible repeats in one scope merge.
        self.check("static int x;\nint main(void){ extern int x; x = 1; return x; }",
                   out=("NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static",
                        "NODE_FUNCTION main #2",
                        "NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static"))
        self.check("int x;\nint main(void){ extern int x; return x; }",
                   out=("NODE_OBJECT x #1 int size=4 align=4 linkage=external duration=static",
                        "NODE_FUNCTION main #2",
                        "NODE_OBJECT x #1 int size=4 align=4 linkage=external duration=static"))
        self.check("int main(void){ extern int x; extern int x; return 0; }",
                   out=("NODE_OBJECT x #2 int size=4 align=4 linkage=external duration=static",
                        "NODE_OBJECT x #2 int size=4 align=4 linkage=external duration=static"))
        self.check("static int x;\nint main(void){ extern int x; extern int x; return x; }",
                   out=("NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static",
                        "NODE_OBJECT x #1 int size=4 align=4 linkage=internal duration=static"))
        # The same-scope clash stays a redeclaration, and the outer
        # binding's type must stay compatible with the block `extern`.
        self.check("int main(void){ int x; extern int x; return 0; }",
                   error="1:35: error: redeclaration of 'x' in the same scope")
        self.check("static int x;\nint main(void){ extern long x; return 0; }",
                   error="2:29: error: conflicting types for 'x'")
        self.check("int main(void){ extern int x; extern long x; return 0; }",
                   error="1:43: error: conflicting types for 'x'")
        # has_prototype separates the empty parameter list `()` from a
        # prototype: a later prototype refines an earlier `f()` in one
        # direction only (6.7.5.3p14-like composite rule).
        self.check("int f();\nint f(int);\nint f(int x){return x;}",
                   out=("NODE_PROTOTYPE f #1 function int params=0",
                        "NODE_PROTOTYPE f #1 function int params=1",
                        "NODE_FUNCTION f #1 function int params=1",
                        "load int x #2"))
        self.check("int f();\nint f(void);",
                   out=("NODE_PROTOTYPE f #1 function int params=0 linkage=external duration=static",
                        "NODE_PROTOTYPE f #1 function int params=0 linkage=external duration=static"))
        # One spec sequence may list several function declarators: each
        # declarator gets its own prototype node.
        self.check("int f(), g();",
                   out=("NODE_PROTOTYPE f #1 function int params=0 linkage=external duration=static",
                        "NODE_PROTOTYPE g #2 function int params=0 linkage=external duration=static"))
        self.check("int f(void), g(void);",
                   out=("NODE_PROTOTYPE f #1", "NODE_PROTOTYPE g #2"))
        self.check("int f(), g(void), h, *i;",
                   out=("NODE_PROTOTYPE f #1", "NODE_PROTOTYPE g #2",
                        "NODE_OBJECT h #3", "NODE_OBJECT i #4"))
        # Mixing static with non-static linkage is an error in both orders
        # for objects; a function redeclared `static` after a visible
        # external declaration is the same 6.2.2p7 violation.
        self.check("int x;\nstatic int x;",
                   error="2:12: error: static declaration of 'x' follows non-static declaration")
        self.check("static int x;\nint x;",
                   error="2:5: error: non-static declaration of 'x' follows static declaration")
        self.check("extern int g(void);\nstatic int g(void);",
                   error="2:12: error: static declaration of 'g' follows non-static declaration")
        # The has_prototype composite runs one way only: a prototype
        # after `f()` refines it, but `f()` after a prototype withdraws
        # parameter information and conflicts.
        self.check("int f(int);\nint f();",
                   out=("NODE_TRANSLATION_UNIT", "NODE_PROTOTYPE f #1",
                        "NODE_PROTOTYPE f #1"))
        # Qualifiers, arrays, function pointers, typedef and variadics
        # are accepted by the declarator parser.
        self.check("int const x;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT x"))
        self.check("const int x;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT x"))
        self.check("int * const p;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT p"))
        self.check("int a[3];", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT a"))
        self.check("int (*fp)(void);", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT fp"))
        self.check("typedef int t;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT t"))
        self.check("int f(int, ...);", out=("NODE_TRANSLATION_UNIT", "NODE_PROTOTYPE f"))
        # Storage classes belong on declarations, not parameters, and a
        # specifier sequence still needs a type.
        self.check("int f(static int x){return 0;}",
                   error="1:7: error: storage class specified for parameter")
        self.check("static x;",
                   error="1:1: error: expected a type specifier in the declaration specifiers")
        # Non-integer bases stay outside the checked slice, including
        # through pointers, for objects, returns and parameters.
        self.check("float *p;", out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT p"))
        self.check("void x;",
                   error="1:1: error: unsupported declaration specifier 'void'")
        self.check("int f(float);", out=("NODE_TRANSLATION_UNIT", "NODE_PROTOTYPE f"))
        # Pointer assignment rejects distinct pointee kinds/ranges, but
        # accepts targets differing only in signedness as GCC does in its
        # default (non-pedantic) mode.
        self.check("int main(void){int *p; char *c; p = c; return 0;}",
                   error="1:37: error: incompatible type 'pointer' in an assignment to 'pointer'")
        self.check("int main(void){int *p; long *q; p = q; return 0;}",
                   error="1:37: error: incompatible type 'pointer' in an assignment to 'pointer'")
        self.check("int f(int *p){return *p;}"
                   " int main(void){char c; return f(&c);}",
                   error="1:59: error: incompatible argument type 'pointer' for parameter 'pointer'")
        self.check("int main(void){int *p; p += 1; return 0;}",
                   out=("NODE_TRANSLATION_UNIT", "NODE_FUNCTION main"))
        self.check("int main(void){unsigned int u = 1; int *p = &u;"
                   " unsigned int *q = &u; p = q; q = p; return *p - 1;}",
                   out=("NODE_OBJECT p #3", "NODE_OBJECT q #4",
                        "NODE_ASSIGN = assign pointer",
                        "NODE_ASSIGN = assign pointer"))
        self.check("int f(int *p){return *p;}"
                   " int main(void){unsigned int u = 3; return f(&u) - 3;}",
                   out=("NODE_FUNCTION f", "NODE_FUNCTION main"))
        self.check("unsigned int g; unsigned int *f(void){return &g;}"
                   " int *h(void){unsigned int *p = &g; return p;}",
                   out=("NODE_FUNCTION f", "NODE_FUNCTION h"))
        # A null pointer constant converts to any object pointer and
        # `void *` interchanges with object pointers (6.5.16.1p1).
        self.check("int main(void){int *p = 0; p = 0; return 0;}",
                   out=("NODE_OBJECT p #2", "NODE_ASSIGN = assign pointer"))
        self.check("int main(void){int *p; void *v; p = v; v = p; return 0;}",
                   out=("NODE_OBJECT p #2", "NODE_OBJECT v #3",
                        "NODE_ASSIGN = assign pointer",
                        "NODE_ASSIGN = assign pointer"))
        self.check("int main(void){int *p; void *v; if (p == v) return 1;"
                   " if (p != v) return 2; if (p == 0) return 3;"
                   " if (p < v) return 4; if (p >= 0) return 5;"
                   " if (0 < p) return 6; if (v != 0) return 7; return 0;}",
                   out=("NODE_BINARY == eq int", "NODE_BINARY != ne int",
                        "NODE_BINARY == eq int", "NODE_BINARY < lt int",
                        "NODE_BINARY >= ge int", "NODE_BINARY < lt int",
                        "NODE_BINARY != ne int"))
        # GCC accepts comparisons between distinct pointer types and
        # signedness variants with -Wcompare-distinct-pointer-types.
        self.check("int main(void){int *p; long *q; return p == q;}",
                   out=("NODE_BINARY == eq int",))
        self.check("int main(void){int *p; int **q; return p != q;}",
                   out=("NODE_BINARY != ne int",))
        self.check("int main(void){int *p; unsigned int *u;"
                   " return (p == u) + (p != u);}",
                   out=("NODE_BINARY == eq int", "NODE_BINARY != ne int"))
        self.check("int main(void){int *p; char *q;"
                   " return (p < q) + (p <= q) + (p > q) + (p >= q);}",
                   out=("NODE_BINARY < lt int", "NODE_BINARY <= le int",
                        "NODE_BINARY > gt int", "NODE_BINARY >= ge int"))
        self.check("int main(void){int *p; int *q; return p == q;}",
                   out=("NODE_BINARY == eq int",))
        # A block-scope `extern` binds the outer entity (6.2.2p4), so a
        # later declaration of the same name in that block redeclares it
        # (6.7p3) and rejects, with or without an initializer or an
        # intervening nested block.
        self.check("int x; int main(void){ extern int x; int x; return 0; }",
                   error="1:42: error: redeclaration of 'x' in the same scope")
        self.check("static int x; int main(void){ extern int x; static int x; }",
                   error="1:56: error: redeclaration of 'x' in the same scope")
        self.check("int x; int main(){ extern int x; int x = 2; return x; }",
                   error="1:38: error: redeclaration of 'x' in the same scope")
        self.check("int x; int main(){ { extern int x; int x; } }",
                   error="1:40: error: redeclaration of 'x' in the same scope")
        self.check("int x; int main(){ extern int x; int *x; }",
                   error="1:39: error: redeclaration of 'x' in the same scope")
        self.check("int x; int main(){ extern int x; extern int x; int x; }",
                   error="1:52: error: redeclaration of 'x' in the same scope")
        # 6.9.1p3: a function definition stands alone; it cannot follow
        # another declarator of the same declaration, while prototype
        # lists keep parsing.
        self.check("int f(), g(void) { return 0; }",
                   error="1:18: error: function definition after ',' in a declaration")
        self.check("int x, g(void){return 0;}",
                   error="1:15: error: function definition after ',' in a declaration")
        self.check("int f(), g();",
                   out=("NODE_PROTOTYPE f #1", "NODE_PROTOTYPE g #2"))
        self.check("int f(void), g(void);",
                   out=("NODE_PROTOTYPE f #1", "NODE_PROTOTYPE g #2"))

    def test_sizeof(self):
        # Task 11: `sizeof` is a reserved keyword (6.4.1), so it can no
        # longer name a declarator.
        self.check("int sizeof;",
                   error="1:5: error: expected identifier")
        # The type-name form (6.5.3p2a) folds to the target size with
        # type unsigned long, which size_t is on LP64 (6.5.3p4); an
        # abstract declarator is only ever a `*` chain.
        self.check("int a = sizeof(int);",
                   out=("NODE_OBJECT a #1",
                        "NODE_SIZEOF constant unsigned long 4 of int"))
        self.check("int b = sizeof(char *);",
                   out=("NODE_SIZEOF constant unsigned long 8 of pointer"))
        self.check("int c = sizeof(long long);",
                   out=("NODE_SIZEOF constant unsigned long 8 of long long"))
        self.check("int d = sizeof(void *);",
                   out=("NODE_SIZEOF constant unsigned long 8 of pointer"))
        self.check("int e = sizeof(double);",
                   out=("NODE_SIZEOF constant unsigned long 8 of double"))
        # The expression form (6.5.3p2b) takes the size of the operand's
        # type without evaluating it; a parenthesized operand is still an
        # expression, not a type-name.
        self.check("int x;\nint s = sizeof x;",
                   out=("NODE_SIZEOF constant unsigned long 4",
                        "NODE_IDENT x load int x #1"))
        self.check("int x;\nint s = sizeof(x);",
                   out=("NODE_SIZEOF constant unsigned long 4",
                        "NODE_IDENT x load int x #1"))
        # A nested `sizeof` has no operand type to fold: the operand of
        # sizeof is a unary-expression and `sizeof` itself is not one.
        self.check("int s = sizeof sizeof 1;",
                   error="1:16: error: unsupported sizeof operand: nested 'sizeof'")
        # Applying sizeof to void or to a function type is invalid
        # (6.5.3p4); unsupported abstract declarator shapes keep their
        # located wording, never "expected identifier".
        self.check("int v = sizeof(void);",
                   error="1:9: error: invalid application of 'sizeof' to void type")
        self.check("int f(void);\nint s = sizeof f;",
                   error="2:9: error: invalid application of 'sizeof' to a function type")
        self.check("int s = sizeof(int (*)(int));",
                   out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT s", "NODE_SIZEOF"))
        self.check("int s = sizeof(const int);",
                   out=("NODE_TRANSLATION_UNIT", "NODE_OBJECT s", "NODE_SIZEOF"))
        self.check("int s = sizeof(int x;",
                   error="1:20: error: expected ')'")
        # The result of a shift is the integer-promoted type of its left
        # operand (6.5.7p3); the right operand only needs integer type.
        self.check("int main(void){int r = 1 << 1L; return r;}",
                   out=("NODE_BINARY << shl int",
                        "NODE_CONST 1 constant int 1"))
        self.check("int main(void){unsigned char c = 0; int r = c << 1ULL; return r;}",
                   out=("NODE_BINARY << shl int",
                        "NODE_IDENT c load unsigned char c #2"))
        # A rejected declaration still leaves the parser-built `sizeof`
        # operand of a later item adopted: the sweep releases every
        # derived type on the rejection path.
        self.check("int x = 1lul; int y = sizeof(int *);",
                   error="1:9: error: malformed integer constant '1lul'")
        self.check("int main(void){int x = 1lul; int y = sizeof(int *); return 0;}",
                   error="1:24: error: malformed integer constant '1lul'")
        # The rejection can also strike inside the failing item's own
        # initializer, before the checker reaches the `sizeof` sibling;
        # the sweep then covers that initializer too, whatever
        # expression shape carries the operand.
        self.check("int a = missing + sizeof(int *);",
                   error="1:9: error: undeclared identifier 'missing'")
        self.check("int a = missing ? 1 : sizeof(int *);",
                   error="1:9: error: undeclared identifier 'missing'")
        self.check("int a = f(sizeof(int *));",
                   error="1:9: error: undeclared identifier 'f'")
        self.check("int a = arr[sizeof(int *)];",
                   error="1:9: error: undeclared identifier 'arr'")
        self.check("int x = 1lul; int y = f(sizeof(int *));",
                   error="1:9: error: malformed integer constant '1lul'")
        self.check("int x = 1lul; int y = arr[sizeof(int *)];",
                   error="1:9: error: malformed integer constant '1lul'")
        self.check("int main(void){int a = missing + sizeof(int *); return 0;}",
                   error="1:24: error: undeclared identifier 'missing'")
        # Mirror image: the checker adopted the operand before the
        # failure, so the sweep must not adopt it a second time.
        self.check("int a = sizeof(int *) + missing;",
                   error="1:25: error: undeclared identifier 'missing'")

    def test_smoke(self):
        # Inline smoke program, checked for the nested nodes in order.
        source = (
            "int main(void) {\n"
            "  int i = 0;\n"
            "  while (i < 3) {\n"
            "    if (i == 1) {\n"
            "      return i;\n"
            "    }\n"
            "    i = i + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
        )
        self.check(source,
                   out=("NODE_TRANSLATION_UNIT", "NODE_FUNCTION main",
                        "NODE_WHILE", "NODE_IF", "NODE_RETURN"))

    def test_stmts(self):
        # Jump statements resolve against their enclosing construct:
        # `break` and `continue` need an iteration statement (6.8.6),
        # `case` and `default` need a switch, and a case value is an
        # integer constant expression distinct in its switch (6.8.1p4).
        self.check("int main(void) { break; return 0; }",
                   error="1:18: error: break statement not within loop or switch")
        self.check("int main(void) { continue; return 0; }",
                   error="1:18: error: continue statement not within loop")
        self.check("int main(void) { case 1: ; return 0; }",
                   error="1:18: error: case label not within a switch statement")
        self.check("int main(void) { default: ; return 0; }",
                   error="1:18: error: default label not within a switch statement")
        # `break` also exits a switch (6.8.6.3).
        self.check("int main(void) { switch (1) { case 1: break; } return 0; }",
                   out=("NODE_SWITCH", "NODE_CASE", "NODE_BREAK"))
        self.check("int main(void) { while (1) break; return 0; }",
                   out=("NODE_WHILE", "NODE_BREAK"))
        self.check("int main(void) { int i = 0; while (i < 5) { i = i + 1; if (i == 2) continue; i = 9; } return i; }",
                   out=("NODE_WHILE", "NODE_CONTINUE"))
        # A case label folds to an integer; a variable, a division by
        # zero and a duplicate value reject, while folded expressions
        # with distinct values accept.
        self.check("int main(void) { int x = 1; switch (1) { case x: ; } return 0; }",
                   error="1:47: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 1/0: ; } return 0; }",
                   error="1:37: error: case label is not an integer constant expression")
        # A shift whose count reaches or exceeds the operand width is
        # outside the constant range (6.5.7p3) and rejects.
        self.check("int main(void) { switch (1) { case 1 << 100: return 2; } return 0; }",
                   error="1:38: error: case label is not an integer constant expression")
        # 6.5.7p3/p4: the count is below the promoted left-operand width
        # and a signed left operand stays non-negative with a
        # representable result; unsigned or in-range shifts keep folding.
        self.check("int main(void) { switch (1) { case 1 << 31: return 2; } return 0; }",
                   error="1:38: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 1 << 32: return 2; } return 0; }",
                   error="1:38: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 1 << 40: return 2; } return 0; }",
                   error="1:38: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 1 << 63: return 2; } return 0; }",
                   error="1:38: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 1LL << 63: return 2; } return 0; }",
                   error="1:40: error: case label is not an integer constant expression")
        self.check("int main(void) { switch (1) { case 0 << 31: return 2; } return 0; }",
                   out=("NODE_CASE", "NODE_BINARY << shl int",
                        "NODE_CONST 0 constant int 0",
                        "NODE_CONST 31 constant int 31",
                        "NODE_RETURN return int", "NODE_CONST 2 constant int 2"))
        self.check("int main(void) { switch (1) { case 1LL << 62: return 2; } return 0; }",
                   out=("NODE_CASE", "NODE_BINARY << shl long long",
                        "NODE_CONST 1LL constant long long 1LL",
                        "NODE_CONST 62 constant int 62",
                        "NODE_RETURN return int", "NODE_CONST 2 constant int 2"))
        self.check("int main(void) { switch (1) { case 1u << 31: return 2; } return 0; }",
                   out=("NODE_CASE", "NODE_BINARY << shl unsigned int",
                        "NODE_CONST 1u constant unsigned int 1u",
                        "NODE_CONST 31 constant int 31",
                        "NODE_RETURN return int", "NODE_CONST 2 constant int 2"))
        self.check("int main(void) { switch (1) { case 1: ; case 1: ; } return 0; }",
                   error="1:41: error: duplicate case value")
        self.check("int main(void) { switch (3) { case 1+2: return 5; case 7-2: return 6; default: return 9; } }",
                   out=("NODE_CASE", "NODE_CONST 5", "NODE_CASE",
                        "NODE_CONST 6", "NODE_DEFAULT"))
        self.check("int main(void) { switch (1) { default: ; default: ; } return 0; }",
                   error="1:42: error: multiple default labels in one switch")
        # Case values live in their own switch: two bodies may repeat one.
        self.check("int main(void) { switch (1) { case 1: ; } switch (2) { case 1: ; } return 0; }",
                   out=("NODE_SWITCH", "NODE_SWITCH"))
        # Labels are function-scoped (6.8.1p3): a duplicate name in one
        # body rejects, the same name in two bodies coexists, and every
        # goto names a label of its own body, forward or into a block.
        self.check("int main(void) { done: return 0; done: ; }",
                   error="1:34: error: duplicate label 'done'")
        self.check("int main(void) { goto nowhere; return 0; }",
                   error="1:18: error: label 'nowhere' used but not defined")
        self.check("int main(void) { goto done; done: return 0; }",
                   out=("NODE_GOTO", "NODE_LABEL done", "NODE_RETURN"))
        self.check("int main(void) { goto in; { in: ; } return 0; }",
                   out=("NODE_GOTO", "NODE_BLOCK", "NODE_LABEL in"))
        self.check("int f(void) { done: return 0; }\nint g(void) { goto done; done: return 1; }",
                   out=("NODE_FUNCTION f", "NODE_LABEL done", "NODE_FUNCTION g",
                        "NODE_GOTO"))
        # The null statement carries no scope (6.8.3) and dumps as its
        # own node; a `do` body runs before its condition is re-tested,
        # and the dump follows the execution order.
        self.check("int main(void) { ; ; { ; } return 0; }",
                   out=("NODE_NULL", "NODE_NULL", "NODE_BLOCK", "NODE_NULL"))
        self.check("int main(void) { int i = 0; do i = i + 1; while (i < 3); return i; }",
                   out=("NODE_DO", "NODE_ASSIGN", "NODE_BINARY <"))
        # A `for` loop declaration is an implicit block declaration, so
        # no storage class may appear in it (6.8.5p3); an ordinary one
        # still checks, and so does a loop declaration.
        self.check("int main(void) { for (static int i = 0;;) break; return 0; }",
                   error="1:23: error: storage class specified in 'for' loop declaration")
        self.check("int main(void) { for (int i = 0; i < 3; i = i + 1) { if (i == 2) break; } return 0; }",
                   out=("NODE_FOR", "NODE_OBJECT i", "NODE_BREAK"))
        # A bare `void` parameter is out of this slice and says so at
        # its specifier, in a definition and in a prototype alike.
        self.check("int f(void, int) { return 0; }\nint main(void) { return f(1,2); }",
                   error="1:7: error: unsupported parameter type 'void'")
        self.check("int f(void, int);\nint main(void) { return 0; }",
                   error="1:7: error: unsupported parameter type 'void'")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[1:])
