#!/usr/bin/env python3
"""End-to-end tests for the native qcc driver, backend and linker selection."""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
IS_WINDOWS = os.name == "nt"
QCC = os.path.join(BUILD, "qcc.exe" if IS_WINDOWS else "qcc")
HAVE_GCC = shutil.which("gcc") is not None
HAVE_CC = shutil.which("cc") is not None
FIXTURES = os.path.join(REPO, "tests", "e2e")
LOCATED = re.compile(r"(^\S+:\d+:\d+: error: |^qcc: error: )")
REJECT = {"reject_global_init.c"}


def run(cmd, cwd=None, env=None, timeout=20, preexec_fn=None):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True,
                          text=True, timeout=timeout, preexec_fn=preexec_fn)


def write_c(path, text):
    Path(path).write_text(textwrap.dedent(text).strip())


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

    @unittest.skipUnless(HAVE_GCC, "requires gcc for reference execution")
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
            write_c(src, """
                int main(void) { return 42; }
            """)
            overwrite = run([QCC, "test.c", "-o", "./test.c"], cwd=tmp)
            self.assertNotEqual(overwrite.returncode, 0)
            self.assertIn("also an input", overwrite.stderr)
            result = run([QCC, "test.c"], cwd=tmp)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((result.stdout, result.stderr), ("", ""))
            out = str(Path(tmp, "a.out"))
            self.assertEqual(run([out], cwd=tmp).returncode, 42)
            # A failed link must leave the last good executable intact.
            write_c(src, """
                int missing(void);
                int main(void) { return missing(); }
            """)
            failed = run([QCC, "test.c"], cwd=tmp)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("missing", failed.stderr)
            self.assertEqual(run([out], cwd=tmp).returncode, 42)

    def test_multiple_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "main.c"), """
                int answer(void);
                int main(void) { return answer(); }
            """)
            write_c(Path(tmp, "answer.c"), """
                int answer(void) { return 37; }
            """)
            for args in (["-v", "main.c", "answer.c", "-oprog"],
                         ["-c", "answer.c"], ["main.c", "answer.o", "-o", "prog"]):
                with self.subTest(args=args):
                    result = run([QCC, *args], cwd=tmp)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    if "-v" in args:
                        self.assertTrue(
                            any(tool in result.stderr
                                for tool in ("clang", "cc", "gcc", "mingw")))
                    if "-c" not in args:
                        self.assertEqual(
                            run([str(Path(tmp, "prog"))], cwd=tmp).returncode, 37)
                        Path(tmp, "prog").unlink()
            bad = run([QCC, "-c", "main.c", "answer.c", "-o", "one.o"], cwd=tmp)
            self.assertNotEqual(bad.returncode, 0)
            self.assertFalse(Path(tmp, "one.o").exists())

    def test_parallel_jobs(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "a.c"), """
                int a(void) { return 5; }
            """)
            write_c(Path(tmp, "b.c"), """
                int b(void) { return 6; }
            """)
            write_c(Path(tmp, "main.c"), """
                int a(void);
                int b(void);
                int main(void) { return a() + b(); }
            """)
            build = run([QCC, "-j", "3", "main.c", "a.c", "b.c", "-o", "prog"],
                        cwd=tmp)
            self.assertEqual(build.returncode, 0, build.stderr)
            self.assertEqual(run([str(Path(tmp, "prog"))], cwd=tmp).returncode, 11)
            objs = run([QCC, "-j2", "-c", "a.c", "b.c"], cwd=tmp)
            self.assertEqual(objs.returncode, 0, objs.stderr)
            self.assertTrue(Path(tmp, "a.o").is_file())
            self.assertTrue(Path(tmp, "b.o").is_file())
            bad = run([QCC, "-j", "0", "main.c"], cwd=tmp)
            self.assertEqual(bad.returncode, 2)
            self.assertIn("usage: qcc", bad.stderr)

    def test_stack_protector(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "probe.c"), """
                int f(int x) { char buf[16]; buf[0] = (char)x; return buf[0]; }
                int main(void) { return f(42) == 42 ? 0 : 1; }
            """)
            def object_bytes(*flags):
                out = Path(tmp, "out.o")
                res = run([QCC, *flags, "-c", "probe.c", "-o", str(out)],
                          cwd=tmp)
                self.assertEqual(res.returncode, 0, res.stderr)
                return out.read_bytes()
            default = object_bytes()
            self.assertIn(b"__qcc_stack_chk_guard_init", default)
            self.assertIn(b"__qcc_stack_chk_guard", default)
            self.assertIn(b"__stack_chk_fail", default)
            self.assertIn(b"__qcc_stack_chk_guard",
                          object_bytes("-fstack-protector-all"))
            no_guard = object_bytes("-fno-stack-protector")
            self.assertNotIn(b"__qcc_stack_chk_guard", no_guard)
            self.assertNotIn(b"__stack_chk_fail", no_guard)
            for flags in ([], ["-fstack-protector-all"],
                          ["-fno-stack-protector"]):
                exe = Path(tmp, "probe")
                build = run([QCC, *flags, "probe.c", "-o", str(exe)], cwd=tmp)
                self.assertEqual(build.returncode, 0, build.stderr)
                self.assertEqual(run([str(exe)], cwd=tmp).returncode, 0)

    def test_windows_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "probe.c"), """
                struct pair { long a; void *b; };
                struct pair make(long a, void *b);
                long use(struct pair p) { return p.a; }
                int printf(const char *fmt, ...);
                int f(int x) { struct pair p = make(x, (void *)0);
                    return (int)use(p); }
            """)
            syntax = run([QCC, "--target=amd64_win", "-fsyntax-only",
                          "probe.c"], cwd=tmp)
            self.assertEqual(syntax.returncode, 0, syntax.stderr)
            win_obj = Path(tmp, "win.o")
            res = run([QCC, "--target=amd64_win", "-fstack-protector-all",
                       "-c", "probe.c", "-o", str(win_obj)], cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            data = win_obj.read_bytes()
            self.assertEqual(data[:2], bytes([0x64, 0x86]))
            self.assertIn(b"__qcc_stack_chk_guard", data)
            elf_obj = Path(tmp, "elf.o")
            res = run([QCC, "--target=amd64_sysv", "-c", "probe.c",
                       "-o", str(elf_obj)], cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            elf = elf_obj.read_bytes()
            self.assertEqual(elf[:4], bytes([0x7F]) + b"ELF")
            self.assertEqual(int.from_bytes(elf[18:20], "little"), 0x3E)
            rejected = run([QCC, "--target=amd64_win", "-S", "probe.c",
                            "-o", str(Path(tmp, "out.s"))], cwd=tmp)
            self.assertNotEqual(rejected.returncode, 0)
            self.assertIn("-S", rejected.stderr)
            self.assertFalse(Path(tmp, "out.s").exists())

    def test_frontend_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "unit.c")
            write_c(src, """
                int answer(void) { return 42; }
            """)
            env = dict(os.environ, PATH="")
            check = run([QCC, "-fsyntax-only", src.name], cwd=tmp, env=env)
            self.assertEqual(check.returncode, 0, check.stderr)
            self.assertEqual(check.stdout, "")
            ast = run([QCC, "--dump-ast", src.name], cwd=tmp, env=env)
            self.assertEqual(ast.returncode, 0, ast.stderr)
            self.assertIn("NODE_CONST 42", ast.stdout)
            write_c(src, """
                int bad(void) { return unknown; }
            """)
            bad = run([QCC, "-fsyntax-only", src.name], cwd=tmp, env=env)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("unknown", bad.stderr)
            self.assertEqual(os.listdir(tmp), [src.name])

    @unittest.skipUnless(HAVE_GCC, "requires gcc host queries")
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
                    self.assertEqual(actual.returncode, expected.returncode,
                                     actual.stderr)
                    self.assertEqual(actual.stdout, expected.stdout)
                    if expected.returncode:
                        self.assertTrue(actual.stderr)
            version = run([QCC, "-dumpversion"], cwd=tmp)
            self.assertEqual(version.returncode, 0)
            self.assertEqual("qcc " + version.stdout, run([QCC, "--version"]).stdout)
            verbose = run([QCC, "-v", "--help"], cwd=tmp)
            self.assertEqual(verbose.returncode, 0, verbose.stderr)
            self.assertIn("--dump-ast", verbose.stdout)
            self.assertIn("cc1", verbose.stderr)

    def test_phase_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "case.c"), """
                int main(void) { return 19; }
            """)
            args = ["-std=c99", "-no-canonical-prefixes",
                    "case.c", "-o", "my program"]
            dry = run([QCC, "-###", *args], cwd=tmp, env=dict(os.environ, PATH=""))
            self.assertEqual(dry.returncode, 0, dry.stderr)
            self.assertIn('"-c"', dry.stderr)
            self.assertIn('"my program"', dry.stderr)
            self.assertEqual(os.listdir(tmp), ["case.c"])
            build = run([QCC, "-time", "-v", *args], cwd=tmp)
            self.assertEqual(build.returncode, 0, build.stderr)
            self.assertIn("# ", build.stderr)
            self.assertEqual(run([str(Path(tmp, "my program"))],
                                 cwd=tmp).returncode, 19)
            if not IS_WINDOWS:
                link_args = ["-Wl,-Map,link.map", "-Xlinker", "--as-needed",
                             "case.c", "-o", "mapped"]
                mapped = run([QCC, *link_args], cwd=tmp)
                self.assertEqual(mapped.returncode, 0, mapped.stderr)
                self.assertTrue(Path(tmp, "link.map").is_file())
                self.assertEqual(run([str(Path(tmp, "mapped"))],
                                     cwd=tmp).returncode, 19)

    def test_phase_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "main.c"), """
                int main(void) { return 0; }
            """)
            env = dict(os.environ, QCC_LD="qcc-no-such-linker")
            result = run([QCC, "-pass-exit-codes", "main.c"], cwd=tmp, env=env)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot run", result.stderr)
            self.assertFalse(Path(tmp, "a.out").exists())

    @unittest.skipUnless(HAVE_GCC, "requires gcc host pass-through")
    def test_host_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "case.c"), """
                int main(void) { return LEFT + RIGHT; }
            """)
            Path(tmp, "empty.specs").touch()
            args = ["-Wp,-DLEFT=40", "-Xpreprocessor", "-DRIGHT=2",
                    "-std=c11", "--sysroot=/", "-specs=empty.specs",
                    "-foffload=disable", "-g", "-O2", "-Wall", "-fwrapv",
                    "-m64", "--param", "max-inline-insns-single=20", "case.c"]
            for flag in ("-pipe", "-save-temps=cwd", "-save-temps=obj"):
                with self.subTest(flag=flag):
                    build = run([QCC, flag, *args], cwd=tmp)
                    self.assertEqual(build.returncode, 0, build.stderr)
                    self.assertEqual(run([str(Path(tmp, "a.out"))],
                                         cwd=tmp).returncode, 42)
                    saved = list(Path(tmp).glob("*.s"))
                    self.assertEqual(bool(saved), flag != "-pipe")
                    for path in saved:
                        path.unlink()

    def test_language_selection(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "source.o"), """
                int f(void) { return 7; }
            """)
            write_c(Path(tmp, "main.c"), """
                int f(void);
                int main(void) { return f(); }
            """)
            obj = run([QCC, "-c", "main.c"], cwd=tmp)
            self.assertEqual(obj.returncode, 0, obj.stderr)
            link = run([QCC, "-x", "c", "source.o", "-xnone", "main.o"], cwd=tmp)
            self.assertEqual(link.returncode, 0, link.stderr)
            self.assertEqual(run([str(Path(tmp, "a.out"))], cwd=tmp).returncode, 7)
            if HAVE_GCC and not IS_WINDOWS:
                Path(tmp, "cpp").write_text("constexpr int f() { return 3; }")
                Path(tmp, "asm").write_text(".text")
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
            self.assertIn("store 47244640267,", ir)
            for op in ("xor", "or", "and"):
                self.assertIn("=l " + op + " ", ir)
            weighted = ir.split("$weighted(", 1)[1].split("}", 1)[0]
            self.assertEqual(weighted.count("=w mul "), 2)
            self.assertIsNotNone(re.search(r"=w add %t[0-9]+, 2", weighted))
            exe = run([QCC, src, "-o", os.path.join(tmp, "loop")], cwd=tmp)
            self.assertEqual(exe.returncode, 0, exe.stderr)
            self.assertEqual(run([os.path.join(tmp, "loop")], cwd=tmp).returncode, 0)

    def test_loop_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            for qualifier, limit in [("", "7"), ("", "n"), ("volatile", "8")]:
                with self.subTest(qualifier=qualifier, limit=limit):
                    write_c(Path(tmp, "guard.c"), f"""
                        void f({qualifier} int *p, int n) {{
                            for (int i = 0; i < {limit}; i++) p[i] ^= 3;
                        }}
                    """)
                    result = run([QCC, "--dump-ir", "guard.c"], cwd=tmp)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertNotIn("=l xor ", result.stdout)
                    if not qualifier and limit == "7":
                        self.assertEqual(result.stdout.count("=w xor "), 1)

    def test_global_dce(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "unit.c"), """
                static int unused_data = 13;
                static int unused_fn(void) { return unused_data; }
                static int value = 42;
                static int helper(void) { return value; }
                int api(void) { return helper(); }
                int (*keep)(void) = helper;
            """)
            result = run([QCC, "-c", "unit.c", "-o", "unit.o"], cwd=tmp)
            self.assertEqual(result.returncode, 0, result.stderr)
            data = Path(tmp, "unit.o").read_bytes()
            for name in (b"api", b"helper", b"value", b"keep"):
                self.assertIn(name, data)
            self.assertNotIn(b"unused_fn", data)
            self.assertNotIn(b"unused_data", data)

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
            e = run([QCC, "-E", "-c", src], cwd=tmp)
            self.assertEqual(e.returncode, 0, e.stderr)
            self.assertIn("int fact", e.stdout)
            ir = run([QCC, "--dump-ir", src], cwd=tmp)
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertIn("function w $main", ir.stdout)
            asm_path = os.path.join(tmp, "basic.s")
            s = run([QCC, "-S", src, "-o", asm_path], cwd=tmp)
            self.assertNotEqual(s.returncode, 0)
            self.assertFalse(os.path.exists(asm_path))
            obj_path = os.path.join(tmp, "basic.o")
            c = run([QCC, "-c", src, "-o", obj_path], cwd=tmp)
            self.assertEqual(c.returncode, 0, c.stderr)
            self.assertGreater(os.path.getsize(obj_path), 0)
            linked = os.path.join(tmp, "linked")
            link = run([QCC, obj_path, "-o", linked], cwd=tmp)
            self.assertEqual(link.returncode, 0, link.stderr)
            exe = run([linked], cwd=tmp)
            self.assertEqual((exe.returncode, exe.stdout),
                             (720 if IS_WINDOWS else 208, "ok" + chr(10)))

    @unittest.skipUnless(HAVE_GCC and not IS_WINDOWS,
                         "requires gcc and math library")
    def test_library_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            prog = Path(tmp, "math.c")
            write_c(prog, """
                double sin(double);
                double cos(double);
                int printf(const char *fmt, ...);
                int main(void) {
                  volatile double x = 0.5;
                  printf("%.6f %.6f", sin(x), cos(x));
                  return 0;
                }
            """)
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
            helper = Path(tmp, "helper.c")
            write_c(helper, """
                int helper_value(void) { return 77; }
            """)
            lib_src = Path(tmp, "libtest.c")
            write_c(lib_src, """
                int helper_value(void);
                int main(void) { return helper_value() == 77 ? 0 : 1; }
            """)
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

    @unittest.skipUnless(HAVE_GCC, "requires gcc reference")
    def test_macro_and_include_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            forced = Path(tmp, "forced.h")
            forced.write_text("#define FORCED_VALUE 40")
            macros = Path(tmp, "macros.h")
            macros.write_text("#define MACRO_VALUE 50")
            os.makedirs(os.path.join(tmp, "sub"))
            src = Path(tmp, "sub", "opts.c")
            write_c(src, """
                int from_forced(void);
                #ifdef REMOVE_ME
                #error REMOVE_ME should be undefined
                #endif
                int main(void) {
                  return FOO + SEP + FORCED_VALUE + MACRO_VALUE == 100 ? 0 : 1;
                }
            """)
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

    @unittest.skipUnless(HAVE_GCC, "requires gcc reference")
    def test_macro_value_newline_is_not_a_directive(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "newline.c")
            write_c(src, """
                int main(void) { return INJECT == 1 ? 0 : 1; }
            """)
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            flags = ["-D", "INJECT=1" + chr(10) + "#error injected"]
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
            (sub / "only_in_source_dir.h").write_text("#define BAD 1")
            src = sub / "main.c"
            write_c(src, """
                int main(void) { return 0; }
            """)
            q = run([QCC, "-include", "only_in_source_dir.h", str(src),
                     "-o", os.path.join(tmp, "q")], cwd=tmp)
            self.assertNotEqual(q.returncode, 0)
            self.assertIn("<command-line>:1:1: error:", q.stderr)
            if HAVE_GCC:
                g = run(["gcc", "-std=c99", "-include", "only_in_source_dir.h",
                         str(src), "-o", os.path.join(tmp, "g")], cwd=tmp)
                self.assertNotEqual(g.returncode, 0)
            (Path(tmp) / "pick.h").write_text("#define PICK 7")
            (sub / "pick.h").write_text("#define PICK 9")
            inc = Path(tmp, "inc")
            inc.mkdir()
            (inc / "pick.h").write_text("#define PICK 11")
            write_c(src, """
                int main(void) { return PICK == 7 ? 0 : 1; }
            """)
            qbin = os.path.join(tmp, "q2")
            q = run([QCC, "-I", str(inc), "-include", "pick.h", str(src),
                     "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(run([qbin], cwd=tmp).returncode, 0)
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
            Path(tmp, "quote", "qh.h").write_text("#define QVAL 11")
            Path(tmp, "isys", "ih.h").write_text("#define ISYSVAL 22")
            Path(tmp, "after", "ah.h").write_text("#define AFTERVAL 33")
            src = Path(tmp, "paths.c")
            write_c(src, """
                #include "qh.h"
                #include <ih.h>
                #include <ah.h>
                int main(void) {
                    return QVAL + ISYSVAL + AFTERVAL == 66 ? 0 : 1;
                }
            """)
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
            bad = Path(tmp, "bad.c")
            write_c(bad, """
                #include <stdio.h>
                int main(void) { return 0; }
            """)
            result = run([QCC, "-nostdinc", str(bad), "-o",
                          os.path.join(tmp, "bad")], cwd=tmp)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot find include file", result.stderr)

    @unittest.skipUnless(not IS_WINDOWS, "requires pthreads")
    def test_pthread_option(self):
        src = os.path.join(FIXTURES, "x86_pthread_tls.c")
        with tempfile.TemporaryDirectory() as tmp:
            qbin = os.path.join(tmp, "q")
            gbin = os.path.join(tmp, "g")
            q = run([QCC, "-pthread", src, "-o", qbin], cwd=tmp)
            self.assertEqual(q.returncode, 0, q.stderr)
            self.assertEqual(q.stderr, "")
            if HAVE_GCC:
                g = run(["gcc", "-std=c99", "-O0", "-pthread", src,
                         "-o", gbin], cwd=tmp)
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
            write_c(src, """
                int main(void) { return 0; }
            """)
            outputs = ["prog", "outmode.o", "outmode.i", "outmode.ir"]
            commands = [
                [QCC, str(src), "-o", os.path.join(tmp, outputs[0])],
                [QCC, "-c", str(src), "-o", os.path.join(tmp, outputs[1])],
                [QCC, "-E", str(src), "-o", os.path.join(tmp, outputs[2])],
                [QCC, "--dump-ir", str(src), "-o", os.path.join(tmp, outputs[3])],
            ]
            for cmd, out in zip(commands, outputs):
                p = run(cmd, cwd=tmp)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(p.stderr, "")
                path = os.path.join(tmp, out)
                self.assertTrue(os.path.isfile(path))
                self.assertFalse(os.path.islink(path))
                self.assertGreater(os.stat(path).st_mode & 0o444, 0)
            if not IS_WINDOWS:
                self.assertTrue(os.access(os.path.join(tmp, outputs[0]), os.X_OK))
            rejected = run([QCC, "-S", str(src), "-o",
                            os.path.join(tmp, "outmode.s")], cwd=tmp)
            self.assertNotEqual(rejected.returncode, 0)
            self.assertFalse(os.path.exists(os.path.join(tmp, "outmode.s")))
            leftovers = [n for n in os.listdir(tmp)
                         if ".qcc." in n or n.endswith(".tmp")]
            self.assertEqual(leftovers, [])

    @unittest.skipUnless(not IS_WINDOWS, "POSIX mode and umask semantics")
    def test_output_exact_modes_and_overwrite(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "mode.c")
            write_c(src, "int main(void) { return 0; }\n")
            cases = [
                ("link", [QCC, str(src), "-o", "link.out"], 0o777),
                ("object", [QCC, "-c", str(src), "-o", "out.o"], 0o666),
                ("preprocess", [QCC, "-E", str(src), "-o", "out.i"], 0o666),
                ("dump-ir", [QCC, "--dump-ir", str(src), "-o", "out.ir"], 0o666),
            ]
            old_umask = os.umask(0o022)
            try:
                for name, cmd, base in cases:
                    with self.subTest(mode=name):
                        out = os.path.join(tmp, cmd[-1])
                        Path(out).write_bytes(b"old contents")
                        os.chmod(out, 0o600)
                        p = run(cmd, cwd=tmp)
                        self.assertEqual(p.returncode, 0, p.stderr)
                        self.assertEqual(p.stderr, "")
                        self.assertEqual(os.stat(out).st_mode & 0o777,
                                         base & ~0o022)
                        self.assertGreater(os.path.getsize(out), 0)
                        leftovers = [n for n in os.listdir(tmp)
                                     if ".qcc." in n or n.endswith(".tmp")]
                        self.assertEqual(leftovers, [])
            finally:
                os.umask(old_umask)

    @unittest.skipUnless(not IS_WINDOWS, "POSIX mode and umask semantics")
    def test_output_derived_paths_and_stdout_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            sub = Path(tmp, "sub")
            sub.mkdir()
            src = sub / "derived.c"
            write_c(src, "int main(void) { return 0; }\n")
            before = set(os.listdir(tmp))
            for flag in ("-E", "--dump-ir"):
                with self.subTest(stdout=flag):
                    p = run([QCC, flag, "sub/derived.c"], cwd=tmp)
                    self.assertEqual(p.returncode, 0, p.stderr)
                    self.assertEqual(p.stderr, "")
                    self.assertNotEqual(p.stdout, "")
                    self.assertEqual(set(os.listdir(tmp)), before)
            old_umask = os.umask(0o077)
            try:
                p = run([QCC, "-c", "sub/derived.c"], cwd=tmp)
                self.assertEqual(p.returncode, 0, p.stderr)
                derived = os.path.join(tmp, "derived.o")
                self.assertTrue(os.path.isfile(derived))
                self.assertFalse(os.path.exists(
                    os.path.join(tmp, "sub", "derived.o")))
                self.assertEqual(os.stat(derived).st_mode & 0o777, 0o600)
            finally:
                os.umask(old_umask)
            work = Path(tmp, "work")
            work.mkdir()
            old_umask = os.umask(0o027)
            try:
                p = run([QCC, str(src)], cwd=str(work))
                self.assertEqual(p.returncode, 0, p.stderr)
                a_out = os.path.join(str(work), "a.out")
                self.assertTrue(os.path.isfile(a_out))
                self.assertEqual(os.stat(a_out).st_mode & 0o777, 0o750)
                p = run([QCC, "-E", str(src), "-o", "out.i"],
                        cwd=str(work))
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(
                    os.stat(os.path.join(str(work), "out.i")).st_mode & 0o777,
                    0o640)
            finally:
                os.umask(old_umask)

    def test_derived_output_input_collision(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = b"int collide(void) { return 1; }\n"
            for name, args in (
                    ("object", ["-c", "-x", "c", "input.o"]),
                    ("object-dot-path", ["-c", "-x", "c", "./input.o"])):
                with self.subTest(case=name):
                    Path(tmp, "input.o").write_bytes(source)
                    p = run([QCC, *args], cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn(
                        "qcc: error: output 'input.o' is also an input file",
                        p.stderr)
                    self.assertEqual(Path(tmp, "input.o").read_bytes(), source)
            write_c(Path(tmp, "safe.c"), """
                int safe(void) { return 2; }
            """)
            write_c(Path(tmp, "clash.c"), """
                int clash(void) { return 3; }
            """)
            Path(tmp, "clash.o").write_bytes(source)
            p = run([QCC, "-c", "-x", "c", "safe.c", "clash.o", "clash.c"],
                    cwd=tmp)
            self.assertNotEqual(p.returncode, 0)
            self.assertIn("qcc: error: output 'clash.o' is also an input file",
                          p.stderr)
            self.assertEqual(Path(tmp, "clash.o").read_bytes(), source)
            self.assertFalse(Path(tmp, "safe.o").exists())
            for name, flag, filename in (
                    ("preprocess", "-E", "clobber.i"),
                    ("dump-ir", "--dump-ir", "clobber.ir")):
                with self.subTest(case=name):
                    path = Path(tmp, filename)
                    path.write_bytes(source)
                    p = run([QCC, flag, "-x", "c", filename, "-o", filename],
                            cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn(
                        "qcc: error: output '%s' is also an input file" %
                        filename, p.stderr)
                    self.assertEqual(path.read_bytes(), source)
            for flag in ("-E", "--dump-ir"):
                with self.subTest(stdout=flag):
                    Path(tmp, "input.o").write_bytes(source)
                    p = run([QCC, flag, "-x", "c", "input.o"], cwd=tmp)
                    self.assertEqual(p.returncode, 0, p.stderr)
                    self.assertNotEqual(p.stdout, "")
                    self.assertEqual(Path(tmp, "input.o").read_bytes(), source)

    @unittest.skipIf(IS_WINDOWS, "symlink/hardlink alias checks are POSIX-only")
    def test_derived_output_alias_via_link(self):
        # Regression for the Fix A collision check: the planned derived
        # output must be compared to every input by st_dev/st_ino, so an
        # output path that aliases an input through a symlink or hardlink
        # is rejected even when the path strings differ.
        with tempfile.TemporaryDirectory() as tmp:
            source = b"int collide(void) { return 1; }"
            safe = b"int safe(void) { return 2; }"
            write_c(Path(tmp, "safe.c"), "int safe(void) { return 2; }\n")
            write_c(Path(tmp, "collide.c"), "int collide(void) { return 1; }\n")
            for mode in ("symlink", "hardlink"):
                with self.subTest(case=mode):
                    alias = Path(tmp, "safe.o")
                    if os.path.lexists(alias):
                        alias.unlink()
                    if mode == "symlink":
                        os.symlink("collide.c", alias)
                    else:
                        os.link(Path(tmp, "collide.c"), alias)
                    p = run([QCC, "-c", "safe.c", "collide.c"], cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn("qcc: error: output 'safe.o' is also an "
                                  "input file", p.stderr)
                    self.assertEqual(Path(tmp, "collide.c").read_bytes(),
                                     source)
                    if mode == "symlink":
                        self.assertTrue(os.path.islink(alias))
                    else:
                        self.assertTrue(alias.is_file())
                        self.assertFalse(os.path.islink(alias))
                        self.assertEqual(os.stat(alias).st_ino,
                                         os.stat(Path(tmp,
                                                     "collide.c")).st_ino)
                    self.assertEqual(Path(tmp, "safe.c").read_bytes(), safe)
                with self.subTest(case="%s-self" % mode):
                    # A derived output that aliases its own input under a
                    # different path: tmp/input.o links to sub/input.o, so
                    # `qcc -c -x c sub/input.o` plans the output "input.o"
                    # in the current directory with the same inode.
                    sub = os.path.join(tmp, "sub")
                    os.makedirs(sub, exist_ok=True)
                    Path(sub, "input.o").write_bytes(source)
                    alias = Path(tmp, "input.o")
                    if mode == "symlink":
                        os.symlink(os.path.join("sub", "input.o"), alias)
                    else:
                        os.link(Path(sub, "input.o"), alias)
                    p = run([QCC, "-c", "-x", "c", os.path.join("sub",
                                                               "input.o")],
                            cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn("qcc: error: output 'input.o' is also an "
                                  "input file", p.stderr)
                    self.assertEqual(Path(sub, "input.o").read_bytes(), source)
                    alias.unlink()
                    shutil.rmtree(sub, ignore_errors=True)
                with self.subTest(case="%s-derived-to-own-input" % mode):
                    # The derived output of one input aliases that same
                    # input: safe.o is a link to safe.c itself.
                    alias = Path(tmp, "safe.o")
                    if os.path.lexists(alias):
                        alias.unlink()
                    if mode == "symlink":
                        os.symlink("safe.c", alias)
                    else:
                        os.link(Path(tmp, "safe.c"), alias)
                    p = run([QCC, "-c", "safe.c"], cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn("qcc: error: output 'safe.o' is also an "
                                  "input file", p.stderr)
                    self.assertEqual(Path(tmp, "safe.c").read_bytes(), safe)
                    alias.unlink()

    def test_output_failure_preserves_destination(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "main.c")
            write_c(src, "int main(void) { return 0; }\n")
            bad = Path(tmp, "bad.c")
            write_c(bad, "int main(void) { return ; }\n")
            dst = os.path.join(tmp, "preserved.out")
            new_bytes = b"existing destination"

            def reset_dst():
                Path(dst).write_bytes(new_bytes)
                if not IS_WINDOWS:
                    os.chmod(dst, 0o640)

            def check_dst(case):
                self.assertEqual(Path(dst).read_bytes(), new_bytes, case)
                if not IS_WINDOWS:
                    self.assertEqual(os.stat(dst).st_mode & 0o777, 0o640, case)
                leftovers = [n for n in os.listdir(tmp)
                             if ".qcc." in n or n.endswith(".tmp")]
                self.assertEqual(leftovers, [], case)

            cases = [
                ("reject-object", [QCC, "-c", str(bad), "-o", dst]),
                ("reject-preprocess", [QCC, "-E", str(Path(tmp, "missing.c")),
                                       "-o", dst]),
                ("reject-dump-ir", [QCC, "--dump-ir", str(bad), "-o", dst]),
                ("reject-link", [QCC, str(bad), "-o", dst]),
            ]
            for name, cmd in cases:
                with self.subTest(case=name):
                    reset_dst()
                    p = run(cmd, cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    check_dst(name)
            with self.subTest(case="failed-tool"):
                reset_dst()
                env = dict(os.environ)
                env["PATH"] = "/nonexistent"
                p = run([QCC, str(src), "-o", dst], cwd=tmp, env=env)
                self.assertNotEqual(p.returncode, 0)
                self.assertIn("cannot run", p.stderr)
                check_dst("failed-tool")
            if not IS_WINDOWS:
                import resource
                import signal

                def limit_output():
                    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
                    resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))

                for name, flag in (("write-preprocess", "-E"),
                                   ("write-object", "-c"),
                                   ("write-dump-ir", "--dump-ir")):
                    with self.subTest(case=name):
                        reset_dst()
                        p = run([QCC, flag, str(src), "-o", dst], cwd=tmp,
                                preexec_fn=limit_output)
                        self.assertNotEqual(p.returncode, 0)
                        self.assertNotEqual(p.stderr, "")
                        check_dst(name)
            for name, args in (
                    ("rename-link", [QCC, str(src)]),
                    ("rename-object", [QCC, "-c", str(src)]),
                    ("rename-preprocess", [QCC, "-E", str(src)]),
                    ("rename-dump-ir", [QCC, "--dump-ir", str(src)])):
                with self.subTest(case=name):
                    outdir = "outdir-" + name
                    os.mkdir(os.path.join(tmp, outdir))
                    sentinel = Path(tmp, outdir, "keep.txt")
                    sentinel.write_text("keep")
                    p = run(args + ["-o", outdir], cwd=tmp)
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn("cannot write '" + outdir + "'", p.stderr)
                    self.assertTrue(os.path.isdir(os.path.join(tmp, outdir)))
                    self.assertEqual(sentinel.read_text(), "keep")
                    leftovers = [n for n in os.listdir(tmp)
                                 if n.startswith(outdir + ".qcc.")]
                    self.assertEqual(leftovers, [], name)

    @unittest.skipUnless(not IS_WINDOWS, "TMPDIR retention semantics")
    def test_keep_temps_cleans_failed_output_target(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmpdir:
            tmpbase = tempfile.mkdtemp(dir=tmpdir)
            with tempfile.TemporaryDirectory() as work:
                outdir = os.path.join(work, "outdir")
                os.mkdir(outdir)
                env = dict(os.environ)
                env["TMPDIR"] = tmpbase
                p = run([QCC, "--keep-temps", src, "-o", outdir], cwd=work,
                        env=env)
                self.assertNotEqual(p.returncode, 0)
                self.assertTrue(os.path.isdir(outdir))
                self.assertEqual(
                    [n for n in os.listdir(work)
                     if n.startswith("outdir.qcc.")], [])
                self.assertIn("temporary files in", p.stderr)
                kept = [n for n in os.listdir(tmpbase)
                        if os.path.isdir(os.path.join(tmpbase, n))]
                self.assertGreaterEqual(len(kept), 1)
                for d in kept:
                    shutil.rmtree(os.path.join(tmpbase, d))
            with tempfile.TemporaryDirectory() as work:
                out = os.path.join(work, "out")
                env = dict(os.environ)
                env["TMPDIR"] = tmpbase
                env["PATH"] = "/nonexistent"
                p = run([QCC, "--keep-temps", src, "-o", out], cwd=work,
                        env=env)
                self.assertNotEqual(p.returncode, 0)
                self.assertFalse(os.path.exists(out))
                self.assertEqual(
                    [n for n in os.listdir(work) if n.startswith("out.qcc.")],
                    [])
                self.assertIn("temporary files in", p.stderr)
                kept = [n for n in os.listdir(tmpbase)
                        if os.path.isdir(os.path.join(tmpbase, n))]
                self.assertGreaterEqual(len(kept), 1)
                for d in kept:
                    shutil.rmtree(os.path.join(tmpbase, d))

    def test_toolchain_failure(self):
        src = os.path.join(FIXTURES, "basic.c")
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "bad")
            env = dict(os.environ)
            env["PATH"] = "/nonexistent"
            p = run([QCC, src, "-o", out], cwd=tmp, env=env)
            self.assertGreater(p.returncode, 0)
            self.assertEqual(p.stdout, "")
            missing = "clang" if IS_WINDOWS else "cc"
            self.assertIn("cannot run '" + missing + "'", p.stderr)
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
            with tempfile.TemporaryDirectory() as work:
                out = os.path.join(work, "prog")
                env = dict(os.environ)
                env["TMPDIR"] = tmpbase
                p = run([QCC, src, "-o", out], cwd=work, env=env)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(os.listdir(tmpbase), [])


class NativeBackend(unittest.TestCase):
    def test_direct_object_and_link(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "main.c"), """
                int main(void) { return 7; }
            """)
            obj = Path(tmp, "main.o")
            c = run([QCC, "-c", "main.c", "-o", str(obj)], cwd=tmp)
            self.assertEqual(c.returncode, 0, c.stderr)
            self.assertTrue(obj.is_file())
            self.assertGreater(obj.stat().st_size, 0)
            exe = Path(tmp, "app")
            linked = run([QCC, str(obj), "-o", str(exe)], cwd=tmp)
            self.assertEqual(linked.returncode, 0, linked.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 7)

    def test_multi_source_o2_globals_calls_indirect_fp(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "a.c"), """
                int counter = 5;
                int table[3] = {1, 2, 3};
                int add(int x, int y) { return x + y + counter; }
                double scale(double x) { return x * 2.5; }
            """)
            write_c(Path(tmp, "b.c"), """
                extern int counter;
                extern int table[3];
                extern int add(int, int);
                extern double scale(double);
                int main(void) {
                  int (*fn)(int, int) = add;
                  if (table[0] + table[1] + table[2] != 6) return 1;
                  if (counter != 5) return 2;
                  if (fn(10, 20) != 35) return 3;
                  if ((long long)(scale(4.0) * 2.0) != 20) return 4;
                  if ((int)scale(2.0) != 5) return 5;
                  return 0;
                }
            """)
            exe = Path(tmp, "multi")
            res = run([QCC, "-O2", "a.c", "b.c", "-o", str(exe)], cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 0)

    def test_windows_and_sysv_objects_and_rejected_assembly(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "p.c"), """
                int g = 3;
                int f(int x) { return x + g; }
                int main(void) { return f(4) == 7 ? 0 : 1; }
            """)
            win_obj = Path(tmp, "win.o")
            w = run([QCC, "--target=amd64_win", "-c", "p.c",
                     "-o", str(win_obj)], cwd=tmp)
            self.assertEqual(w.returncode, 0, w.stderr)
            data = win_obj.read_bytes()
            self.assertEqual(data[:2], bytes([0x64, 0x86]))
            elf_obj = Path(tmp, "elf.o")
            e = run([QCC, "--target=amd64_sysv", "-c", "p.c",
                     "-o", str(elf_obj)], cwd=tmp)
            self.assertEqual(e.returncode, 0, e.stderr)
            elf = elf_obj.read_bytes()
            self.assertEqual(elf[:4], bytes([0x7F]) + b"ELF")
            self.assertEqual(int.from_bytes(elf[18:20], "little"), 0x3E)
            s = run([QCC, "-S", "p.c", "-o", str(Path(tmp, "p.s"))], cwd=tmp)
            self.assertNotEqual(s.returncode, 0)
            self.assertIn("not supported", s.stderr)
            self.assertFalse(Path(tmp, "p.s").exists())

    def test_default_stack_protector_runtime(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "sp.c"), """
                unsigned long long __qcc_stack_chk_guard(void);
                int main(void) { return __qcc_stack_chk_guard() != 0 ? 0 : 1; }
            """)
            exe = Path(tmp, "sp")
            res = run([QCC, "sp.c", "-o", str(exe)], cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 0)

    def test_x86_intrinsics_multi_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "a.c"), """
                #include <x86intrin.h>
                unsigned long long a_stamp(void) {
                  unsigned long long t;
                  _mm_lfence();
                  t = __rdtsc();
                  _mm_mfence();
                  _mm_sfence();
                  _mm_pause();
                  return t;
                }
            """)
            write_c(Path(tmp, "b.c"), """
                #include <x86intrin.h>
                unsigned long long b_stamp(unsigned int *aux) {
                  _mm_lfence();
                  return __rdtscp(aux);
                }
            """)
            write_c(Path(tmp, "main.c"), """
                unsigned long long a_stamp(void);
                unsigned long long b_stamp(unsigned int *aux);
                int main(void) {
                  unsigned int aux = 0xDEADBEEFu;
                  unsigned long long t0 = a_stamp();
                  unsigned long long t1 = b_stamp(&aux);
                  if (t0 == 0 || t1 == 0)
                    return 1;
                  if (aux == 0xDEADBEEFu) {
                    aux = 0xBAADF00Du;
                    t1 = b_stamp(&aux);
                    if (t1 == 0)
                      return 2;
                    if (aux == 0xBAADF00Du)
                      return 3;
                  }
                  return 0;
                }
            """)
            exe = Path(tmp, "intrinsics")
            res = run([QCC, "-O2", "a.c", "b.c", "main.c", "-o", str(exe)],
                      cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 0)

    def test_linker_env_override(self):
        override = "clang-cl" if IS_WINDOWS else "cc"
        if not shutil.which(override):
            self.skipTest("linker %s not installed" % override)
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "m.c"), """
                int main(void) { return 9; }
            """)
            exe = Path(tmp, "m")
            env = dict(os.environ, QCC_LD=override)
            res = run([QCC, "m.c", "-o", str(exe)], cwd=tmp, env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 9)

    @unittest.skipUnless(not IS_WINDOWS and HAVE_CC, "requires POSIX cc")
    def test_sysv_link_with_cc(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_c(Path(tmp, "e.c"), """
                int g = 2;
                double twice(double x) { return x * 2.0; }
                int main(void) {
                  return (int)twice(3.0) + g == 8 ? 0 : 1;
                }
            """)
            exe = Path(tmp, "e")
            res = run([QCC, "--target=amd64_sysv", "e.c", "-o", str(exe)],
                      cwd=tmp)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(run([str(exe)], cwd=tmp).returncode, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
