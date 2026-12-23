import os
import shlex
import stat
import subprocess
import sys
import tempfile
import time
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNNER = os.path.join(REPO, "tools", "run_fuzz.py")
QCC = os.path.join(REPO, "qcc")
sys.path.insert(0, os.path.join(REPO, "tools"))

import fuzz_generator
import fuzz_mutations
import run_fuzz


class FuzzRunnerTests(unittest.TestCase):
    def _run(self, *args):
        return subprocess.run(
            [sys.executable, RUNNER] + list(args),
            cwd=REPO,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def test_bounded_cli_runs(self):
        if not os.path.exists(QCC):
            self.skipTest("qcc binary is not built")
        proc = self._run(
            "--qcc", QCC, "--cc", "gcc",
            "--seed", "7", "--iterations", "2",
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("seed=7", proc.stdout)

    def test_failure_reports_reproduction(self):
        proc = self._run(
            "--qcc", "/bin/false", "--cc", "gcc",
            "--seed", "11", "--iterations", "1",
        )
        self.assertNotEqual(proc.returncode, 0)
        output = proc.stdout + proc.stderr
        self.assertIn("seed=11", output)
        self.assertIn("case=0", output)
        self.assertIn("--replay 0", output)
        self.assertIn("category=", output)

    def _script(self, root, name, body):
        path = os.path.join(root, name)
        with open(path, "w") as handle:
            handle.write("#!/bin/sh\n" + body + "\n")
        os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)
        return path

    def _emit_compiler(self, root, name, output, exit_code=0):
        return self._script(
            root, name,
            "out=''\n"
            "while [ $# -gt 0 ]; do\n"
            "  if [ \"$1\" = '-o' ]; then out=\"$2\"; shift 2; else shift; fi\n"
            "done\n"
            "if [ -n \"$out\" ]; then\n"
            "  printf '#!/bin/sh\\nprintf \"%s\\\\n\"\\n' > \"$out\"\n"
            "  chmod +x \"$out\"\n"
            "fi\n"
            "exit %d" % (output, exit_code))

    def test_valid_oracle_detects_mismatch_and_signature(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._emit_compiler(root, "fakecc", "from-gcc")
            qcc = self._emit_compiler(root, "fakeqcc", "from-qcc")
            case = run_fuzz.FuzzInput(
                source="int main(void) { return 0; }\n",
                category="arithmetic", kind="valid",
                iteration=0, case_index=0)
            outcome = run_fuzz.run_valid_case(
                case, root, qcc, cc, 5.0)
            self.assertFalse(outcome.passed)
            self.assertEqual(outcome.failure.failure_class, "stdout-mismatch")
            self.assertIn("line-0", outcome.failure.detail)
            self.assertEqual(
                outcome.failure.signature,
                "valid:stdout-mismatch:stdout:line-0")

    def test_invalid_oracle_acceptance_is_failure(self):
        with tempfile.TemporaryDirectory() as root:
            accepted = self._script(root, "accept", "exit 0")
            silent = self._script(root, "silent", "echo nope >&2; exit 1")
            case = run_fuzz.FuzzInput(
                source="int main(void) { @\n",
                category="arithmetic", kind="invalid",
                iteration=0, case_index=0)
            first = run_fuzz.run_invalid_case(
                case, os.path.join(root, "one"), accepted, 5.0)
            self.assertFalse(first.passed)
            self.assertEqual(first.failure.failure_class, "qcc-accepted")
            second = run_fuzz.run_invalid_case(
                case, os.path.join(root, "two"), silent, 5.0)
            self.assertFalse(second.passed)
            self.assertEqual(
                second.failure.failure_class, "diagnostic-missing")

    def test_mutated_oracle_accepts_clean_accept_or_reject(self):
        with tempfile.TemporaryDirectory() as root:
            case = run_fuzz.FuzzInput(
                source="int main(void) { return 0; }\n",
                category="arithmetic", kind="mutated",
                iteration=0, case_index=0, mutation_index=0)
            accepted = self._script(root, "mut-accept", "exit 0")
            reject = self._script(
                root, "mut-reject", "echo 'case.c:1: error: bad' >&2; exit 1")
            silent = self._script(root, "mut-silent", "exit 1")
            signaler = self._script(root, "mut-signal", "kill -SEGV $$")
            sleeper = self._script(root, "mut-sleep", "sleep 5")
            leftover = self._script(
                root, "mut-leftover",
                "for last; do :; done\n"
                "dir=$(dirname \"$last\")\n"
                "touch \"$dir/leftover.o\"\n"
                "echo 'case.c:1: error: bad' >&2\nexit 1")
            sanitized = self._script(
                root, "mut-san",
                "echo 'AddressSanitizer: heap-buffer-overflow' >&2\nexit 0")

            def check(name, script, timeout=5.0):
                return run_fuzz.run_mutated_case(
                    case, os.path.join(root, name), script, timeout)

            self.assertTrue(check("a", accepted).passed)
            self.assertTrue(check("r", reject).passed)
            bad = check("s", silent)
            self.assertFalse(bad.passed)
            self.assertEqual(bad.failure.failure_class, "diagnostic-missing")
            sig = check("g", signaler)
            self.assertFalse(sig.passed)
            self.assertEqual(sig.failure.failure_class, "qcc-signal")
            slow = check("t", sleeper, timeout=0.2)
            self.assertFalse(slow.passed)
            self.assertEqual(slow.failure.failure_class, "qcc-timeout")
            left = check("l", leftover)
            self.assertFalse(left.passed)
            self.assertEqual(left.failure.failure_class, "leftover-files")
            san = check("san", sanitized)
            self.assertFalse(san.passed)
            self.assertEqual(san.failure.failure_class, "sanitizer")

    def test_error_normalization_strips_location(self):
        first = run_fuzz.normalize_error_detail(
            "/tmp/a/foo.c:12:5: error: expected ';' before '}' token\n"
            "second error line\n")
        second = run_fuzz.normalize_error_detail(
            "foo.c:99:1: error:   expected ';'   before '}' token\n")
        self.assertEqual(first, second)
        one = run_fuzz.make_failure(
            "valid", "qcc-reject", first, "message")
        two = run_fuzz.make_failure(
            "valid", "qcc-reject", second, "message")
        self.assertEqual(one.signature, two.signature)
        self.assertEqual(
            one.signature,
            "valid:qcc-reject:expected ';' before '}' token")

    def _passing_compiler(self, root, name, logging=False):
        log_scan = ""
        if logging:
            log_scan = (
                "mode=compile\n"
                "src=''\n"
                "for arg in \"$@\"; do\n"
                "  if [ \"$arg\" = '-fsyntax-only' ]; then mode=syntax; fi\n"
                "  case \"$arg\" in *.c) src=\"$arg\";; esac\n"
                "done\n"
                "if [ -n \"$FAKE_LOG\" ] && [ -n \"$src\" ]; then\n"
                "  printf 'MODE=%s\\n' \"$mode\" >> \"$FAKE_LOG\"\n"
                "  cat \"$src\" >> \"$FAKE_LOG\"\n"
                "  printf '===END===\\n' >> \"$FAKE_LOG\"\n"
                "fi\n")
        body = (
            log_scan +
            "for arg in \"$@\"; do\n"
            "  if [ \"$arg\" = '-fsyntax-only' ]; then exec gcc \"$@\"; fi\n"
            "done\n"
            "out=''\n"
            "prev=''\n"
            "for arg in \"$@\"; do\n"
            "  if [ \"$prev\" = '-o' ]; then out=\"$arg\"; fi\n"
            "  prev=\"$arg\"\n"
            "done\n"
            "if [ -n \"$out\" ]; then\n"
            "  cat > \"$out\" <<'SCRIPT'\n"
            "#!/bin/sh\n"
            "echo ok\n"
            "SCRIPT\n"
            "  chmod +x \"$out\"\n"
            "fi\n"
            "exit 0")
        return self._script(root, name, body)

    def _failing_compiler(self, root, name):
        body = (
            "echo 'case.c:1: error: fake boom' >&2\n"
            "exit 1")
        return self._script(root, name, body)

    def _gcc_wrapper(self, root, name="gccwrap"):
        return self._script(root, name, 'exec gcc "$@"')

    def test_corpus_save_atomic_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._passing_compiler(root, "qcc")
            corpus = os.path.join(root, "corpus")
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "31",
                "--iterations", "2", "--mutations", "0",
                "--corpus", corpus)
            self.assertEqual(proc.returncode, 0,
                             proc.stdout + proc.stderr)
            generated = fuzz_generator.ProgramGenerator(31)
            expected = set()
            for index in range(2):
                category = fuzz_generator.CATEGORIES[
                    index % len(fuzz_generator.CATEGORIES)]
                case = generated.valid_case(index, category)
                digest = run_fuzz.content_hash(case.source)
                expected.add(digest + ".c")
            files = sorted(os.listdir(corpus))
            c_files = [name for name in files if name.endswith(".c")]
            self.assertEqual(set(c_files), expected)
            for name in c_files:
                digest = name[:-2]
                with open(os.path.join(corpus, name), "rb") as handle:
                    raw = handle.read()
                self.assertEqual(run_fuzz.content_hash(raw), digest)
                meta = os.path.join(corpus, digest + ".json")
                self.assertTrue(os.path.exists(meta))
            before = {}
            for name in files:
                path = os.path.join(corpus, name)
                with open(path, "rb") as handle:
                    before[name] = (handle.read(), os.stat(path).st_mtime_ns)
            again = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "31",
                "--iterations", "2", "--mutations", "0",
                "--corpus", corpus)
            self.assertEqual(again.returncode, 0,
                             again.stdout + again.stderr)
            for name, (data, mtime) in before.items():
                path = os.path.join(corpus, name)
                with open(path, "rb") as handle:
                    self.assertEqual(handle.read(), data)
                self.assertEqual(os.stat(path).st_mtime_ns, mtime)

    def test_corpus_is_mutation_base_not_valid_case(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._passing_compiler(root, "qcc", logging=True)
            corpus = os.path.join(root, "corpus")
            os.makedirs(corpus)
            corpus_source = (
                "/* corpus marker */\n"
                "int corpus_helper(void) { return 7; }\n")
            with open(os.path.join(corpus, "base.c"), "w") as handle:
                handle.write(corpus_source)
            log = os.path.join(root, "qcc.log")
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "99",
                "--iterations", "2", "--mutations", "1",
                "--corpus", corpus, "--env", "FAKE_LOG=" + log)
            self.assertEqual(proc.returncode, 0,
                             proc.stdout + proc.stderr)
            with open(log) as handle:
                raw = handle.read()
            entries = []
            for block in raw.split("===END===\n"):
                if not block.strip():
                    continue
                first, _, source = block.partition("\n")
                entries.append((first, source))
            compiles = [src for mode, src in entries
                        if mode == "MODE=compile"]
            self.assertTrue(compiles)
            self.assertNotIn(corpus_source, compiles)
            expected_mutation = fuzz_mutations.general_mutation(
                corpus_source, 99, 1, ordinal=0).source
            syntax = [src for mode, src in entries
                      if mode == "MODE=syntax"]
            self.assertIn(expected_mutation, syntax)
            log2 = os.path.join(root, "qcc2.log")
            proc2 = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "99",
                "--iterations", "2", "--mutations", "0",
                "--corpus", corpus, "--env", "FAKE_LOG=" + log2)
            self.assertEqual(proc2.returncode, 0,
                             proc2.stdout + proc2.stderr)
            with open(log2) as handle:
                raw2 = handle.read()
            self.assertNotIn(expected_mutation, raw2)

    def test_artifacts_metadata_and_signature_grouping(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._failing_compiler(root, "qcc")
            artifacts = os.path.join(root, "artifacts")
            args = [
                "--qcc", qcc, "--cc", cc, "--seed", "13",
                "--iterations", "3", "--mutations", "0",
                "--max-failures", "0", "--artifacts", artifacts,
                "--no-minimize",
            ]
            proc = self._run(*args)
            self.assertEqual(proc.returncode, 1)
            self.assertIn("count=3", proc.stdout)
            dirs = [name for name in os.listdir(artifacts)
                    if os.path.isdir(os.path.join(artifacts, name))]
            self.assertEqual(len(dirs), 1)
            first_dir = os.path.join(artifacts, dirs[0])
            metadata_path = os.path.join(first_dir, "metadata.json")
            with open(metadata_path) as handle:
                metadata = run_fuzz.json.load(handle)
            self.assertIn("corpus", metadata)
            self.assertIn("input", metadata)
            self.assertIn("reproduce", metadata)
            self.assertIn("--replay", metadata["reproduce"])
            before = open(metadata_path, "rb").read()
            case_before = open(os.path.join(first_dir, "case.c"), "rb").read()
            again = self._run(*args)
            self.assertEqual(again.returncode, 1)
            dirs_after = [name for name in os.listdir(artifacts)
                          if os.path.isdir(os.path.join(artifacts, name))]
            self.assertEqual(len(dirs_after), 2)
            self.assertIn(dirs[0], dirs_after)
            self.assertEqual(open(metadata_path, "rb").read(), before)
            self.assertEqual(
                open(os.path.join(first_dir, "case.c"), "rb").read(),
                case_before)

    def test_auto_minimize_and_offline_minimize_case(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._gcc_wrapper(root)
            qcc = self._failing_compiler(root, "qcc")
            auto_art = os.path.join(root, "auto")
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "5",
                "--iterations", "1", "--mutations", "0",
                "--artifacts", auto_art, "--minimize-time", "1")
            self.assertEqual(proc.returncode, 1)
            auto_dirs = [os.path.join(auto_art, name)
                         for name in os.listdir(auto_art)
                         if os.path.isdir(os.path.join(auto_art, name))]
            self.assertEqual(len(auto_dirs), 1)
            auto_dir = auto_dirs[0]
            original = open(os.path.join(auto_dir, "case.c")).read()
            minimized_path = os.path.join(auto_dir, "case.min.c")
            self.assertTrue(os.path.exists(minimized_path))
            minimized = open(minimized_path).read()
            self.assertLess(len(minimized), len(original))
            with open(os.path.join(auto_dir, "metadata.json")) as handle:
                metadata = run_fuzz.json.load(handle)
            self.assertIn("minimized", metadata)

            offline_art = os.path.join(root, "offline")
            proc2 = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "5",
                "--iterations", "1", "--mutations", "0",
                "--artifacts", offline_art, "--no-minimize")
            self.assertEqual(proc2.returncode, 1)
            off_dirs = [os.path.join(offline_art, name)
                        for name in os.listdir(offline_art)
                        if os.path.isdir(os.path.join(offline_art, name))]
            off_dir = off_dirs[0]
            case_path = os.path.join(off_dir, "case.c")
            original_bytes = open(case_path, "rb").read()
            self.assertFalse(os.path.exists(
                os.path.join(off_dir, "case.min.c")))
            proc3 = self._run(
                "--minimize-case", off_dir, "--qcc", qcc, "--cc", cc,
                "--minimize-time", "1")
            self.assertEqual(proc3.returncode, 0,
                             proc3.stdout + proc3.stderr)
            self.assertEqual(open(case_path, "rb").read(), original_bytes)
            self.assertTrue(os.path.exists(
                os.path.join(off_dir, "case.min.c")))

            bad = os.path.join(root, "bad.c")
            bad_source = "int main(void) { @ }\n"
            with open(bad, "w") as handle:
                handle.write(bad_source)
            accept_qcc = self._script(
                root, "accept_qcc",
                "if [ \"$1\" = '-fsyntax-only' ]; then exit 0; fi\n"
                "exit 1")
            proc4 = self._run(
                "--minimize-case", bad, "--kind", "invalid",
                "--qcc", accept_qcc, "--cc", cc, "--minimize-time", "1")
            self.assertEqual(proc4.returncode, 0,
                             proc4.stdout + proc4.stderr)
            self.assertEqual(open(bad).read(), bad_source)
            bad_min = os.path.join(root, "bad.min.c")
            self.assertTrue(os.path.exists(bad_min))
            self.assertLess(len(open(bad_min).read()), len(bad_source))

    def test_replay_snapshot_mismatch(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._passing_compiler(root, "qcc")
            corpus = os.path.join(root, "corpus")
            artifacts = os.path.join(root, "artifacts")
            os.makedirs(corpus)
            with open(os.path.join(corpus, "one.c"), "w") as handle:
                handle.write("int one(void) { return 1; }\n")
            first = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "21",
                "--iterations", "1", "--mutations", "0",
                "--corpus", corpus, "--artifacts", artifacts)
            self.assertEqual(first.returncode, 0,
                             first.stdout + first.stderr)
            self.assertTrue(os.path.exists(
                os.path.join(artifacts, "campaign.json")))
            with open(os.path.join(corpus, "two.c"), "w") as handle:
                handle.write("int two(void) { return 2; }\n")
            plain_replay = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "21",
                "--iterations", "1", "--mutations", "0",
                "--corpus", corpus, "--replay", "0")
            self.assertNotEqual(plain_replay.returncode, 0)
            self.assertIn("corpus snapshot mismatch",
                          plain_replay.stdout + plain_replay.stderr)
            replay = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "21",
                "--iterations", "1", "--mutations", "0",
                "--corpus", corpus, "--artifacts", artifacts,
                "--replay", "0")
            self.assertNotEqual(replay.returncode, 0)
            output = replay.stdout + replay.stderr
            self.assertIn("corpus snapshot mismatch", output)

    def test_cli_new_options_and_category_filter(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._passing_compiler(root, "qcc")
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "3",
                "--iterations", "2", "--mutations", "0",
                "--category", "arithmetic", "--verbose")
            self.assertEqual(proc.returncode, 0,
                             proc.stdout + proc.stderr)
            cases = [line for line in proc.stdout.splitlines()
                     if "category=" in line and "seed=3" in line
                     and "case=" in line]
            self.assertTrue(cases)
            for line in cases:
                self.assertIn("category=arithmetic", line)
            self.assertIn("seed=3", proc.stdout)
            self.assertIn("iterations=2", proc.stdout)


    def _python_script(self, root, name, body):
        path = os.path.join(root, name)
        with open(path, "w") as handle:
            handle.write("#!/usr/bin/env python3\n" + body + "\n")
        os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)
        return path

    def test_parallel_equivalence_and_deterministic_reporting(self):
        import hashlib
        import re
        import time
        with tempfile.TemporaryDirectory() as root:
            cc = self._python_script(
                root, "fakecc",
                "import os, sys\n"
                "args = sys.argv[1:]\n"
                "if '-fsyntax-only' in args:\n"
                "    sys.exit(1)\n"
                "out = args[args.index('-o') + 1]\n"
                "open(out, 'w').write('#!/bin/sh\\necho ok\\n')\n"
                "os.chmod(out, 0o755)\n")
            generator = fuzz_generator.ProgramGenerator(20261222)
            sources = []
            for index in range(6):
                category = fuzz_generator.CATEGORIES[
                    index % len(fuzz_generator.CATEGORIES)]
                sources.append(generator.valid_case(index, category).source)
            failing = set()
            for index, source in enumerate(sources):
                if index % 2 == 0:
                    failing.add(hashlib.sha256(
                        source.encode()).hexdigest())
            qcc = self._python_script(
                root, "fakeqcc",
                "import hashlib, os, sys, time\n"
                "args = sys.argv[1:]\n"
                "if '-fsyntax-only' in args:\n"
                "    sys.stderr.write('case.c:1: error: fake malformed\\n')\n"
                "    sys.exit(1)\n"
                "src = [a for a in args if a.endswith('.c')][0]\n"
                "data = open(src, 'rb').read()\n"
                "time.sleep(0.3)\n"
                "if hashlib.sha256(data).hexdigest() in %r:\n"
                "    sys.stderr.write('case.c:1: error: fake boom\\n')\n"
                "    sys.exit(1)\n"
                "out = args[args.index('-o') + 1]\n"
                "open(out, 'w').write('#!/bin/sh\\necho ok\\n')\n"
                "os.chmod(out, 0o755)\n" % (failing,))
            base_args = [
                "--qcc", qcc, "--cc", cc, "--seed", "20261222",
                "--iterations", "6", "--mutations", "0",
                "--max-failures", "0", "--no-minimize", "--verbose",
            ]
            start = time.monotonic()
            one = self._run(*(base_args + ["--jobs", "1"]))
            one_elapsed = time.monotonic() - start
            start = time.monotonic()
            four = self._run(*(base_args + ["--jobs", "4"]))
            four_elapsed = time.monotonic() - start
            self.assertEqual(one.returncode, four.returncode)
            self.assertEqual(one.returncode, 1)
            normalized_one = re.sub(
                r"/tmp/qcc-fuzz-[^\s]+", "<workdir>", one.stdout)
            normalized_four = re.sub(
                r"/tmp/qcc-fuzz-[^\s]+", "<workdir>", four.stdout)
            self.assertEqual(normalized_one, normalized_four)
            self.assertLess(four_elapsed, one_elapsed - 0.5,
                            "jobs=4 should run concurrently: "
                            "one=%.2f four=%.2f" %
                            (one_elapsed, four_elapsed))

    def test_early_stop_cancels_later_inflight_processes(self):
        import time
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            body = (
                "mode=compile\n"
                "src=''\n"
                "for arg in \"$@\"; do\n"
                "  if [ \"$arg\" = '-fsyntax-only' ]; then mode=syntax; fi\n"
                "  case \"$arg\" in *.c) src=\"$arg\";; esac\n"
                "done\n"
                "if [ \"$mode\" = syntax ]; then\n"
                "  echo 'case.c:1: error: fake malformed' >&2\n"
                "  exit 1\n"
                "fi\n"
                "case \"$src\" in\n"
                "  *valid-0-*) sleep 0.5; echo 'case.c:1: error: fake boom' >&2; exit 1;;\n"
                "  *valid-*) touch \"$FAKE_START\" 2>/dev/null || true\n"
                "    sleep \"${FAKE_SLEEP:-4}\"\n"
                "    touch \"$FAKE_FINISH\" 2>/dev/null || true\n"
                "    echo 'case.c:1: error: fake boom' >&2; exit 1;;\n"
                "esac\n"
                "echo 'case.c:1: error: fake boom' >&2\n"
                "exit 1")
            qcc = self._script(root, "qcc", body)
            start_mark = os.path.join(root, "started")
            finish_mark = os.path.join(root, "finished")
            begin = time.monotonic()
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "17",
                "--iterations", "2", "--mutations", "0",
                "--jobs", "4", "--max-failures", "1",
                "--timeout", "6", "--no-minimize",
                "--env", "FAKE_START=" + start_mark,
                "--env", "FAKE_FINISH=" + finish_mark,
                "--env", "FAKE_SLEEP=4")
            elapsed = time.monotonic() - begin
            self.assertNotEqual(proc.returncode, 0)
            self.assertLess(elapsed, 3.0)
            self.assertTrue(os.path.exists(start_mark),
                            "later case should have started concurrently")
            self.assertFalse(os.path.exists(finish_mark),
                             "cancelled child process must not finish")
            self.assertEqual(proc.stdout.count("qcc fuzz: FAIL"), 1)
            self.assertIn("count=1", proc.stdout)
            time.sleep(0.15)
            self.assertFalse(os.path.exists(finish_mark))
            start2 = os.path.join(root, "started2")
            finish2 = os.path.join(root, "finished2")
            proc2 = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "17",
                "--iterations", "2", "--mutations", "0",
                "--jobs", "4", "--max-failures", "0",
                "--timeout", "6", "--no-minimize",
                "--env", "FAKE_START=" + start2,
                "--env", "FAKE_FINISH=" + finish2,
                "--env", "FAKE_SLEEP=0")
            self.assertEqual(proc2.returncode, 1)
            self.assertIn("count=2", proc2.stdout)
            self.assertTrue(os.path.exists(finish2))

    def test_parallel_artifacts_one_per_signature(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._passing_compiler(root, "cc")
            qcc = self._failing_compiler(root, "qcc")
            artifacts = os.path.join(root, "artifacts")
            proc = self._run(
                "--qcc", qcc, "--cc", cc, "--seed", "23",
                "--iterations", "4", "--mutations", "0",
                "--jobs", "4", "--max-failures", "0",
                "--artifacts", artifacts, "--no-minimize")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("count=4", proc.stdout)
            self.assertIn("representative_case=0", proc.stdout)
            dirs = [name for name in os.listdir(artifacts)
                    if os.path.isdir(os.path.join(artifacts, name))]
            self.assertEqual(len(dirs), 1)
            with open(os.path.join(
                    artifacts, dirs[0], "metadata.json")) as handle:
                metadata = run_fuzz.json.load(handle)
            self.assertEqual(metadata["input"]["iteration"], 0)
            self.assertEqual(metadata["input"]["kind"], "valid")


    def test_sanitizer_target_script_help_or_smoke(self):
        script = os.path.join(REPO, "tools", "run_fuzz_sanitize.py")
        proc = subprocess.run(
            [sys.executable, script, "--help"],
            cwd=REPO, capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("usage:", proc.stdout.lower())

    def test_reproduce_command_quotes_and_preserves_options(self):
        options = {
            "seed": 4,
            "iterations": 3,
            "timeout": 7.5,
            "qcc": "/tmp/qcc build/qcc",
            "cc": "gcc",
            "mutations": 0,
            "category": "arithmetic,bitwise",
            "corpus": "/tmp/corpus dir",
            "artifacts": "/tmp/artifacts dir",
            "env": ["FUZZ_X=value with spaces"],
        }
        case = run_fuzz.FuzzInput(
            source="int main(void){return 0;}\n",
            category="arithmetic", kind="valid", iteration=2, case_index=4)
        command = run_fuzz._reproduce_command(options, case)
        parts = shlex.split(command)
        self.assertEqual(parts[:2], ["python3", "tools/run_fuzz.py"])
        self.assertIn("--replay", parts)
        self.assertEqual(parts[parts.index("--replay") + 1], "2")
        for flag, value in (
                ("--timeout", "7.5"),
                ("--qcc", "/tmp/qcc build/qcc"),
                ("--mutations", "0"),
                ("--category", "arithmetic,bitwise"),
                ("--corpus", "/tmp/corpus dir"),
                ("--artifacts", "/tmp/artifacts dir"),
                ("--env", "FUZZ_X=value with spaces")):
            self.assertIn(flag, parts)
            self.assertEqual(parts[parts.index(flag) + 1], value)

    def test_run_timeout_kills_descendants_with_cancel_token(self):
        token = run_fuzz.WorkerCancellation()
        started = time.monotonic()
        result = run_fuzz._run(
            ["sh", "-c", "sleep 5 & exit 0"],
            0.25, cancel=token, phase="descendant-timeout")
        elapsed = time.monotonic() - started
        self.assertLess(elapsed, 2.0)
        self.assertTrue(result.timed_out)

    def test_invalid_oracle_requires_reference_rejection(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._script(root, "accepting-cc", "exit 0")
            qcc = self._failing_compiler(root, "rejecting-qcc")
            case = run_fuzz.FuzzInput(
                source="int main(void) { return 0; }\n",
                category="invalid", kind="invalid", iteration=0,
                case_index=0)
            outcome = run_fuzz.run_invalid_case(
                case, root, qcc, 5.0, cc=cc)
            self.assertFalse(outcome.passed)
            self.assertIsNotNone(outcome.failure)
            self.assertEqual(
                outcome.failure.failure_class,
                "invalid-reference-accepted")

    def test_mutated_minimizer_preserves_qcc_branch(self):
        with tempfile.TemporaryDirectory() as root:
            cc = self._script(root, "cc", "exit 0")
            qcc = self._script(
                root, "qcc",
                "if [ \"$1\" = '-fsyntax-only' ]; then\n"
                "  if grep -q branchreject \"$2\"; then\n"
                "    touch leftover.o; echo 'case.c:1: error: x' >&2; exit 1\n"
                "  fi\n"
                "  if grep -q branchaccept \"$2\"; then\n"
                "    touch leftover.o; exit 0\n"
                "  fi\n"
                "fi\n"
                "exit 0")
            original = run_fuzz.FuzzInput(
                source="/*branchreject*/ int main(void){return 0;}\n",
                category="mutated", kind="mutated", iteration=0,
                case_index=0)
            workdir = tempfile.mkdtemp(dir=root)
            outcome = run_fuzz.run_mutated_case(
                original, workdir, qcc, 5.0)
            self.assertFalse(outcome.passed)
            failure = outcome.failure
            self.assertIsNotNone(failure)
            self.assertEqual(failure.failure_class, "leftover-files")
            predicate = run_fuzz.make_minimize_predicate(
                original, qcc, cc, 5.0, None, failure)
            self.assertFalse(predicate("int other;\n"))
            branch_mismatch = "/*branchaccept*/ int other;\n"
            self.assertFalse(predicate(branch_mismatch))
            self.assertTrue(predicate(original.source))

    def test_atomic_no_overwrite_race_and_sanitizer_normalization(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "entry.json")
            with open(path, "wb") as handle:
                handle.write(b"original")
            real_exists = run_fuzz.os.path.exists

            def lying_exists(candidate):
                if os.path.abspath(candidate) == os.path.abspath(path):
                    return False
                return real_exists(candidate)

            run_fuzz.os.path.exists = lying_exists
            try:
                wrote = run_fuzz._atomic_write_bytes(
                    path, b"replacement", overwrite=False)
            finally:
                run_fuzz.os.path.exists = real_exists
            self.assertFalse(wrote)
            self.assertEqual(open(path, "rb").read(), b"original")
        first = run_fuzz._sanitizer_detail(
            "==111==ERROR: AddressSanitizer: heap-buffer-overflow on "
            "address 0xdeadbeef at pc 0x1234\n"
            "SUMMARY: AddressSanitizer: heap-buffer-overflow "
            "/tmp/a/case.c:12:34 in fn\n")
        second = run_fuzz._sanitizer_detail(
            "==999==ERROR: AddressSanitizer: heap-buffer-overflow on "
            "address 0xcafebabe at pc 0x9988\n"
            "SUMMARY: AddressSanitizer: heap-buffer-overflow "
            "/tmp/b/case.c:77:9 in fn\n")
        self.assertEqual(first, second)
        self.assertNotIn("0xdeadbeef", first)
        self.assertNotIn("/tmp/a", first)


if __name__ == "__main__":
    unittest.main()
