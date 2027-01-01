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
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
QCC = os.path.join(BUILD, "qcc")
QBE = os.path.join(BUILD, "qcc-qbe") if os.environ.get("QCC_BUNDLED") == "yes" else "qbe"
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

    def test_default_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "test.c")
            src.write_text("int main(void) { return 42; }\n")
            overwrite = run([QCC, "test.c", "-o", "./test.c"], cwd=tmp)
            self.assertNotEqual(overwrite.returncode, 0)
            self.assertIn("also an input", overwrite.stderr)
            result = run([QCC, "test.c"], cwd=tmp)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((result.stdout, result.stderr), ("", ""))
            self.assertEqual(run(["./a.out"], cwd=tmp).returncode, 42)
            # A failed link must leave the last good executable intact.
            src.write_text("int missing(void); int main(void) { return missing(); }\n")
            failed = run([QCC, "test.c"], cwd=tmp)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("missing", failed.stderr)
            self.assertEqual(run(["./a.out"], cwd=tmp).returncode, 42)

    def test_multiple_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "main.c").write_text(
                "int answer(void); int main(void) { return answer(); }\n")
            Path(tmp, "answer.c").write_text("int answer(void) { return 37; }\n")
            for args in (["-v", "main.c", "answer.c", "-oprog"],
                         ["-c", "answer.c"], ["main.c", "answer.o", "-o", "prog"]):
                with self.subTest(args=args):
                    result = run([QCC, *args], cwd=tmp)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    if "-v" in args:
                        self.assertIn("qbe ", result.stderr)
                        self.assertIn("cc ", result.stderr)
                    if "-c" not in args:
                        self.assertEqual(run(["./prog"], cwd=tmp).returncode, 37)
                        Path(tmp, "prog").unlink()
            bad = run([QCC, "-c", "main.c", "answer.c", "-o", "one.o"], cwd=tmp)
            self.assertNotEqual(bad.returncode, 0)
            self.assertFalse(Path(tmp, "one.o").exists())

    def test_parallel_jobs(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "a.c").write_text("int a(void) { return 5; }\n")
            Path(tmp, "b.c").write_text("int b(void) { return 6; }\n")
            Path(tmp, "main.c").write_text(
                "int a(void); int b(void); int main(void) { return a() + b(); }\n")
            build = run([QCC, "-j", "3", "main.c", "a.c", "b.c", "-o", "prog"],
                        cwd=tmp)
            self.assertEqual(build.returncode, 0, build.stderr)
            self.assertEqual(run(["./prog"], cwd=tmp).returncode, 11)
            objs = run([QCC, "-j2", "-c", "a.c", "b.c"], cwd=tmp)
            self.assertEqual(objs.returncode, 0, objs.stderr)
            self.assertTrue(Path(tmp, "a.o").is_file())
            self.assertTrue(Path(tmp, "b.o").is_file())
            bad = run([QCC, "-j", "0", "main.c"], cwd=tmp)
            self.assertEqual(bad.returncode, 2)
            self.assertIn("usage: qcc", bad.stderr)

    def test_stack_protector(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "probe.c").write_text(
                "int f(int x) { char buf[16]; buf[0] = (char)x; return buf[0]; }\n"
                "int main(void) { return f(42) == 42 ? 0 : 1; }\n"
            )
            def assembly(*flags):
                out = Path(tmp, "out.s")
                res = run([QCC, *flags, "-S", "probe.c", "-o", str(out)],
                          cwd=tmp)
                self.assertEqual(res.returncode, 0, res.stderr)
                return out.read_text()
            default = assembly()
            self.assertIn("__qcc_stack_chk_guard_init", default)
            self.assertIn("__qcc_stack_chk_guard", default)
            self.assertIn("__stack_chk_fail", default)
            self.assertIn("%fs:0x28", default)
            self.assertIn("__qcc_stack_chk_guard", assembly("-fstack-protector-all"))
            no_guard = assembly("-fno-stack-protector")
            self.assertNotIn("__qcc_stack_chk_guard", no_guard)
            self.assertNotIn("__stack_chk_fail", no_guard)
            build = run([QCC, "probe.c", "-o", "probe"], cwd=tmp)
            self.assertEqual(build.returncode, 0, build.stderr)
            self.assertEqual(run(["./probe"], cwd=tmp).returncode, 0)

    def test_windows_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "probe.c").write_text(
                "struct pair { long a; void *b; };\n"
                "typedef char qcc_assert_llp64["
                "(sizeof(long) == 4 && sizeof(void *) == 8) ? 1 : -1];\n"
                "struct pair make(long a, void *b);\n"
                "long use(struct pair p) { return p.a; }\n"
                "int printf(const char *fmt, ...);\n"
                "int f(int x) { struct pair p = make(x, (void *)0);"
                " return (int)use(p); }\n"
            )
            syntax = run([QCC, "--target=amd64_win", "-fsyntax-only",
                          "probe.c"], cwd=tmp)
            self.assertEqual(syntax.returncode, 0, syntax.stderr)
            out = Path(tmp, "out.s")
            res = run([QCC, "--target=amd64_win", "-fstack-protector-all",
                       "-S", "probe.c", "-o", str(out)], cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            asm = out.read_text()
            self.assertIn("__security_cookie", asm)
            self.assertNotIn("%fs:0x28", asm)

    def test_frontend_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "unit.c")
            src.write_text("int answer(void) { return 42; }\n")
            env = dict(os.environ, PATH="")
            check = run([QCC, "-fsyntax-only", src.name], cwd=tmp, env=env)
            self.assertEqual(check.returncode, 0, check.stderr)
            self.assertEqual(check.stdout, "")
            ast = run([QCC, "--dump-ast", src.name], cwd=tmp, env=env)
            self.assertEqual(ast.returncode, 0, ast.stderr)
            self.assertIn("NODE_CONST 42", ast.stdout)
            src.write_text("int bad(void) { return unknown; }\n")
            bad = run([QCC, "-fsyntax-only", src.name], cwd=tmp, env=env)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("unknown", bad.stderr)
            self.assertEqual(os.listdir(tmp), [src.name])

    def test_driver_queries(self):
        queries = [
            "--target-help", "--help=common", "--help=warnings,^joined",
            "--help=optimizers", "--help=params", "--help=target",
            "-dumpspecs", "-dumpmachine", "-print-search-dirs",
            "-print-libgcc-file-name", "-print-file-name=libgcc.a",
            "-print-prog-name=as", "-print-multiarch", "-print-multi-directory",
            "-print-multi-lib", "-print-multi-os-directory", "-print-sysroot",
            "-print-sysroot-headers-suffix",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for query in queries:
                with self.subTest(query=query):
                    expected = run(["gcc", query], cwd=tmp)
                    actual = run([QCC, query], cwd=tmp)
                    self.assertEqual(actual.returncode, expected.returncode, actual.stderr)
                    self.assertEqual(actual.stdout, expected.stdout)
                    if expected.returncode:
                        self.assertTrue(actual.stderr)
            version = run([QCC, "-dumpversion"], cwd=tmp)
            self.assertEqual(version.returncode, 0)
            self.assertEqual("qcc " + version.stdout, run([QCC, "--version"]).stdout)
            qbe = run([QCC, "-print-prog-name=qbe"], cwd=tmp)
            self.assertTrue(os.path.samefile(qbe.stdout.strip(), shutil.which(QBE)))
            verbose = run([QCC, "-v", "--help"], cwd=tmp)
            self.assertEqual(verbose.returncode, 0, verbose.stderr)
            self.assertIn("--dump-ast", verbose.stdout)
            self.assertIn("cc1", verbose.stderr)

    def test_phase_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.c").write_text("int main(void) { return 19; }\n")
            args = ["-std=c99", "-pie", "-Wa,--noexecstack",
                    "-Xassembler", "--fatal-warnings", "-Wl,-Map,link.map",
                    "-Xlinker", "--as-needed", "-no-canonical-prefixes",
                    "case.c", "-o", "my program"]
            dry = run([QCC, "-###", *args], cwd=tmp, env=dict(os.environ, PATH=""))
            self.assertEqual(dry.returncode, 0, dry.stderr)
            self.assertIn(f'"{QBE}"', dry.stderr)
            self.assertIn('"my program"', dry.stderr)
            self.assertEqual(os.listdir(tmp), ["case.c"])
            build = run([QCC, "-time", "-v", *args], cwd=tmp)
            self.assertEqual(build.returncode, 0, build.stderr)
            self.assertIn(f"# {QBE} ", build.stderr)
            self.assertEqual(build.stderr.count("# cc "), 2)
            self.assertTrue(Path(tmp, "link.map").is_file())
            self.assertEqual(run(["./my program"], cwd=tmp).returncode, 19)
            lib = run([QCC, "-shared", "case.c", "-o", "libtest.so"], cwd=tmp)
            self.assertEqual(lib.returncode, 0, lib.stderr)
            self.assertIn("DYN", run(["readelf", "-h", "libtest.so"], cwd=tmp).stdout)

    def test_phase_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("first", "second"):
                Path(tmp, name + ".c").write_text("int main(void) { return 0; }\n")
            stub = Path(tmp, "qbe")
            stub.write_text("#!/bin/sh\ncase \"$*\" in *second.ssa*) exit 32;; esac\nexit 11\n")
            stub.chmod(0o755)
            args = ["-B", tmp, "first.c", "second.c"]
            self.assertEqual(run([QCC, *args], cwd=tmp).returncode, 1)
            result = run([QCC, "-pass-exit-codes", *args], cwd=tmp)
            self.assertEqual(result.returncode, 32, result.stderr)
            self.assertFalse(Path(tmp, "a.out").exists())

    def test_host_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.c").write_text("int main(void) { return LEFT + RIGHT; }\n")
            Path(tmp, "empty.specs").touch()
            args = ["-Wp,-DLEFT=40", "-Xpreprocessor", "-DRIGHT=2",
                    "-std=c11", "--sysroot=/", "-specs=empty.specs",
                    "-foffload=disable", "-g", "-O2", "-Wall", "-fwrapv",
                    "-m64", "--param", "max-inline-insns-single=20", "case.c"]
            for flag in ("-pipe", "-save-temps=cwd", "-save-temps=obj"):
                with self.subTest(flag=flag):
                    build = run([QCC, flag, *args], cwd=tmp)
                    self.assertEqual(build.returncode, 0, build.stderr)
                    self.assertEqual(run(["./a.out"], cwd=tmp).returncode, 42)
                    saved = list(Path(tmp).glob("*.s"))
                    self.assertEqual(bool(saved), flag != "-pipe")
                    for path in saved:
                        path.unlink()

    def test_language_selection(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "source.o").write_text("int f(void) { return 7; }\n")
            Path(tmp, "main.c").write_text("int f(void); int main(void) { return f(); }\n")
            obj = run([QCC, "-c", "main.c"], cwd=tmp)
            self.assertEqual(obj.returncode, 0, obj.stderr)
            link = run([QCC, "-x", "c", "source.o", "-xnone", "main.o"], cwd=tmp)
            self.assertEqual(link.returncode, 0, link.stderr)
            self.assertEqual(run(["./a.out"], cwd=tmp).returncode, 7)
            Path(tmp, "cpp").write_text("constexpr int f() { return 3; }\n")
            Path(tmp, "asm").write_text(".text\n")
            for lang, name in (("c++", "cpp"), ("assembler", "asm")):
                result = run([QCC, "-x", lang, "-c", name], cwd=tmp)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(Path(tmp, name + ".o").is_file())

    def test_loop_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(FIXTURES, "loop_opt.c")
            result = run([QCC, "--dump-ir", src], cwd=tmp)
            self.assertEqual(result.returncode, 0, result.stderr)
            ir = result.stdout
            self.assertIn("store 47244640267,", ir)  # two copies of 11
            for op in ("xor", "or", "and"):
                self.assertIn("=l " + op + " ", ir)
            weighted = ir.split("$weighted(", 1)[1].split("}", 1)[0]
            self.assertEqual(weighted.count("=w mul "), 2)
            self.assertRegex(weighted, r"=w add %t[0-9]+, 2\n")
            exe = run([QCC, src], cwd=tmp)
            self.assertEqual(exe.returncode, 0, exe.stderr)
            self.assertEqual(run(["./a.out"], cwd=tmp).returncode, 0)

    def test_loop_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            for qualifier, limit in [("", "7"), ("", "n"), ("volatile", "8")]:
                with self.subTest(qualifier=qualifier, limit=limit):
                    Path(tmp, "guard.c").write_text(
                        f"void f({qualifier} int *p, int n) {{"
                        f" for (int i = 0; i < {limit}; i++) p[i] ^= 3; }}")
                    result = run([QCC, "--dump-ir", "guard.c"], cwd=tmp)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertNotIn("=l xor ", result.stdout)
                    if not qualifier:
                        self.assertEqual(result.stdout.count("=w xor "), 1)

    def test_global_dce(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "unit.c").write_text("""
                static int unused_data = 13;
                static int unused_fn(void) { return unused_data; }
                static int value = 42;
                static int helper(void) { return value; }
                int api(void) { return helper(); }
                int (*keep)(void) = helper;
            """)
            result = run([QCC, "-S", "unit.c"], cwd=tmp)
            self.assertEqual(result.returncode, 0, result.stderr)
            asm = Path(tmp, "unit.s").read_text()
            for name in ("api", "helper", "value", "keep"):
                self.assertIn(name + ":", asm)
            self.assertNotIn("unused_fn", asm)
            self.assertNotIn("unused_data", asm)

    def test_trace_passes(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            plain = run([QCC, "--dump-ir", src], cwd=tmp)
            traced = run([QCC, "--trace-passes", "--dump-ir", src], cwd=tmp)
            self.assertEqual(plain.returncode, 0, plain.stderr)
            self.assertEqual(traced.returncode, 0, traced.stderr)
            self.assertEqual(plain.stdout, traced.stdout)
            self.assertNotIn("pass:", plain.stderr)
            for name in ("constfold", "instcombine", "global-dce"):
                self.assertIn("pass: " + name, traced.stderr)

    def test_modes(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            e = run([QCC, "-E", "-S", "-c", src], cwd=tmp)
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

    def test_library_options(self):
        src = Path(FIXTURES) / "x86_float_va.c"
        with tempfile.TemporaryDirectory() as tmp:
            prog = Path(tmp, "math.c")
            prog.write_text(
                "#include <math.h>\n"
                "#include <stdio.h>\n"
                "int main(void) {\n"
                "  volatile double x = 0.5;\n"
                "  printf(\"%.6f %.6f\\n\", sin(x), cos(x));\n"
                "  return 0;\n"
                "}\n")
            for label, lib in (("joined", ["-lm"]),
                               ("separate", ["-l", "m"])):
                qbin = os.path.join(tmp, "q_" + label)
                gbin = os.path.join(tmp, "g_" + label)
                q = run([QCC, str(prog)] + lib + ["-o", qbin], cwd=tmp)
                self.assertEqual(q.returncode, 0, q.stderr)
                self.assertEqual(q.stderr, "")
                g = run(["gcc", "-std=c99", "-O0", str(prog)] + lib +
                        ["-o", gbin], cwd=tmp)
                self.assertEqual(g.returncode, 0, g.stderr)
                qr = run([qbin], cwd=tmp)
                gr = run([gbin], cwd=tmp)
                self.assertEqual((qr.returncode, qr.stdout),
                                 (gr.returncode, gr.stdout))
            # A static archive passed through -L/-l must follow its users.
            helper = Path(tmp, "helper.c")
            helper.write_text("int helper_value(void) { return 77; }\n")
            lib_src = Path(tmp, "libtest.c")
            lib_src.write_text(
                "int helper_value(void);\n"
                "int main(void) { return helper_value() == 77 ? 0 : 1; }\n")
            obj = Path(tmp, "helper.o")
            archive = Path(tmp, "libqccdemo.a")
            self.assertEqual(run(["cc", "-c", str(helper), "-o", str(obj)],
                                 cwd=tmp).returncode, 0)
            self.assertEqual(run(["ar", "rcs", str(archive), str(obj)],
                                 cwd=tmp).returncode, 0)
            built = run([QCC, str(lib_src), "-L" + tmp, "-lqccdemo",
                         "-o", os.path.join(tmp, "static")], cwd=tmp)
            self.assertEqual(built.returncode, 0, built.stderr)
            self.assertEqual(
                run([os.path.join(tmp, "static")], cwd=tmp).returncode, 0)

    def test_macro_and_include_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            forced = Path(tmp, "forced.h")
            forced.write_text("#define FORCED_VALUE 40\n")
            macros = Path(tmp, "macros.h")
            macros.write_text("#define MACRO_VALUE 50\n")
            os.makedirs(os.path.join(tmp, "sub"))
            src = Path(tmp, "sub", "opts.c")
            src.write_text(
                "int from_forced(void);\n"
                "#ifdef REMOVE_ME\n#error REMOVE_ME should be undefined\n#endif\n"
                "int main(void) {\n"
                "  return FOO + SEP + FORCED_VALUE + MACRO_VALUE == 100 ? 0 : 1;\n"
                "}\n")
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            flags = ["-DFOO=1+2", "-D", "SEP=7", "-DREMOVE_ME",
                     "-UREMOVE_ME", "-include", str(forced),
                     "-imacros", str(macros)]
            q = run([QCC] + flags + [str(src), "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            g = run(["gcc", "-std=c99", "-O0"] + flags +
                    [str(src), "-o", gbin], cwd=tmp)
            self.assertEqual(g.returncode, 0, g.stderr)
            self.assertEqual(run([qbin], cwd=tmp).returncode,
                             run([gbin], cwd=tmp).returncode)

    def test_macro_value_newline_is_not_a_directive(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "newline.c")
            src.write_text(
                "int main(void) { return INJECT == 1 ? 0 : 1; }\n")
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            flags = ["-D", "INJECT=1\n#error injected"]
            q = run([QCC] + flags + [str(src), "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            g = run(["gcc", "-std=c99", "-O0"] + flags +
                    [str(src), "-o", gbin], cwd=tmp)
            self.assertEqual(g.returncode, 0, g.stderr)
            self.assertEqual(run([qbin], cwd=tmp).returncode, 0)
            self.assertEqual(run([gbin], cwd=tmp).returncode, 0)

    def test_forced_include_search_starts_at_cwd(self):
        with tempfile.TemporaryDirectory() as tmp:
            sub = Path(tmp, "sub")
            sub.mkdir()
            # A forced include must not fall back to the source file's
            # directory: only cwd and the normal include chain are searched.
            (sub / "only_in_source_dir.h").write_text("#define BAD 1\n")
            src = sub / "main.c"
            src.write_text("int main(void) { return 0; }\n")
            q = run([QCC, "-include", "only_in_source_dir.h", str(src),
                     "-o", os.path.join(tmp, "q")], cwd=tmp)
            self.assertNotEqual(q.returncode, 0)
            self.assertIn("<command-line>:1:1: error:", q.stderr)
            g = run(["gcc", "-std=c99", "-include", "only_in_source_dir.h",
                     str(src), "-o", os.path.join(tmp, "g")], cwd=tmp)
            self.assertNotEqual(g.returncode, 0)
            # cwd wins over the source directory and over -I directories.
            (Path(tmp) / "pick.h").write_text("#define PICK 7\n")
            (sub / "pick.h").write_text("#define PICK 9\n")
            inc = Path(tmp, "inc")
            inc.mkdir()
            (inc / "pick.h").write_text("#define PICK 11\n")
            src.write_text(
                "int main(void) { return PICK == 7 ? 0 : 1; }\n")
            qbin = os.path.join(tmp, "q2")
            q = run([QCC, "-I", str(inc), "-include", "pick.h", str(src),
                     "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(run([qbin], cwd=tmp).returncode, 0)
            # A forced include not in cwd falls through to -I.
            (Path(tmp) / "pick.h").unlink()
            qbin = os.path.join(tmp, "q3")
            q = run([QCC, "-I", str(inc), "-include", "pick.h", str(src),
                     "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(run([qbin], cwd=tmp).returncode, 1)

    def test_include_path_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            for sub in ("quote", "isys", "after"):
                os.makedirs(os.path.join(tmp, sub))
            Path(tmp, "quote", "qh.h").write_text("#define QVAL 11\n")
            Path(tmp, "isys", "ih.h").write_text("#define ISYSVAL 22\n")
            Path(tmp, "after", "ah.h").write_text("#define AFTERVAL 33\n")
            src = Path(tmp, "paths.c")
            src.write_text(
                "#include \"qh.h\"\n"
                "#include <ih.h>\n"
                "#include <ah.h>\n"
                "int main(void) { return QVAL + ISYSVAL + AFTERVAL == 66 ? 0 : 1; }\n")
            qbin = os.path.join(tmp, "q")
            flags = ["-iquote", os.path.join(tmp, "quote"),
                     "-isystem", os.path.join(tmp, "isys"),
                     "-idirafter", os.path.join(tmp, "after")]
            q = run([QCC] + flags + [str(src), "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            self.assertEqual(run([qbin], cwd=tmp).returncode, 0)
            qbin2 = os.path.join(tmp, "q2")
            q = run([QCC, "-nostdinc"] + flags + [str(src), "-o", qbin2],
                    cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(run([qbin2], cwd=tmp).returncode, 0)
            # -nostdinc blocks the standard headers while -isystem still works.
            bad = Path(tmp, "bad.c")
            bad.write_text("#include <stdio.h>\nint main(void) { return 0; }\n")
            result = run([QCC, "-nostdinc", str(bad), "-o",
                          os.path.join(tmp, "bad")], cwd=tmp)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot find include file", result.stderr)

    def test_pthread_option(self):
        src = os.path.join(FIXTURES, "x86_pthread_tls.c")
        with tempfile.TemporaryDirectory() as tmp:
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            q = run([QCC, "-pthread", src, "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            g = run(["gcc", "-std=c99", "-O0", "-pthread", src, "-o", gbin],
                    cwd=tmp)
            self.assertEqual(g.returncode, 0, g.stderr)
            qr = run([qbin], cwd=tmp)
            gr = run([gbin], cwd=tmp)
            self.assertEqual((qr.returncode, qr.stdout),
                             (gr.returncode, gr.stdout))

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

    def test_output_temp_cleanup_and_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "outmode.c")
            src.write_text("int main(void) { return 0; }\n")
            outputs = ["prog", "outmode.o", "outmode.s", "outmode.i",
                       "outmode.ir"]
            commands = [
                [QCC, str(src), "-o", os.path.join(tmp, outputs[0])],
                [QCC, "-c", str(src), "-o", os.path.join(tmp, outputs[1])],
                [QCC, "-S", str(src), "-o", os.path.join(tmp, outputs[2])],
                [QCC, "-E", str(src), "-o", os.path.join(tmp, outputs[3])],
                [QCC, "--dump-ir", str(src), "-o", os.path.join(tmp, outputs[4])],
            ]
            for cmd, out in zip(commands, outputs):
                p = run(cmd, cwd=tmp)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(p.stderr, "")
                path = os.path.join(tmp, out)
                self.assertTrue(os.path.isfile(path))
                self.assertFalse(os.path.islink(path))
                self.assertGreater(os.stat(path).st_mode & 0o444, 0)
            self.assertTrue(os.access(os.path.join(tmp, outputs[0]), os.X_OK))
            leftovers = [n for n in os.listdir(tmp)
                         if ".qcc." in n or n.endswith(".tmp")]
            self.assertEqual(leftovers, [])

    def test_toolchain_failure(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "bad")
            env = dict(os.environ)
            env["PATH"] = "/nonexistent"
            p = run([QCC, src, "-o", out], cwd=tmp, env=env)
            self.assertGreater(p.returncode, 0)
            self.assertEqual(p.stdout, "")
            missing = "qbe" if QBE == "qbe" else "cc"
            self.assertIn(f"cannot run '{missing}'", p.stderr)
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
