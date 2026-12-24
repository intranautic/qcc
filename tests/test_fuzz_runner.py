import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
RUNNER = REPO / "tools" / "run_fuzz.py"


def write_script(path, body):
    path.write_text("#!/bin/sh\n" + textwrap.dedent(body))
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def make_env(root):
    """Create fake csmith and qcc tools plus a fake include directory."""
    tools = root / "bin"
    tools.mkdir()
    include = root / "include"
    include.mkdir()
    (include / "csmith.h").write_text("/* fake csmith header */\n")

    write_script(
        tools / "csmith",
        """
        seed=""
        out=""
        while [ $# -gt 0 ]; do
          case "$1" in
            --seed|-s) seed="$2"; shift;;
            --output|-o) out="$2"; shift;;
          esac
          shift
        done
        if [ -n "$FAKE_CSMITH_LOG" ]; then
          printf '%s\\n' "$seed" >> "$FAKE_CSMITH_LOG"
        fi
        case "$seed" in
          1000) printf '/* seed=%s */ OK\\n' "$seed" > "$out";;
          1001) printf '/* seed=%s */ ERROR\\n' "$seed" > "$out";;
          1002) printf '/* seed=%s */ CRASH\\n' "$seed" > "$out";;
          1003) printf '/* seed=%s */ ABRT\\n' "$seed" > "$out";;
          1004|1007|2000|2001|2002|2003) printf '/* seed=%s */ SLEEP\\n' "$seed" > "$out";;
          1005) printf '/* seed=%s */ NOOUT\\n' "$seed" > "$out";;
          1006) printf '/* seed=%s */ BADOUT\\n' "$seed" > "$out";;
          *) printf '/* seed=%s */ OK\\n' "$seed" > "$out";;
        esac
        exit 0
        """,
    )

    write_script(
        root / "fakeqcc",
        """
        out=""
        src=""
        prev=""
        for arg in "$@"; do
          if [ "$prev" = "-o" ]; then out="$arg"; prev=""; continue; fi
          case "$arg" in
            -o) prev="-o";;
            *.c) src="$arg";;
          esac
        done
        content=$(cat "$src")
        printf 'fake qcc: stdout marker\n'
        case "$content" in
          *CRASH*) kill -SEGV $$;;
          *ABRT*) kill -ABRT $$;;
          *SLEEP*) sleep 2;;
          *ERROR*) printf 'fake qcc: error: semantic failure\\n' >&2; exit 2;;
          *NOOUT*) exit 0;;
          *BADOUT*) printf 'not an ELF file\\n' > "$out"; exit 0;;
        esac
        [ -n "$out" ] || { printf 'fake qcc: missing -o\\n' >&2; exit 1; }
        printf '\\177ELF\\002\\001\\001\\000' > "$out"
        chmod +x "$out"
        exit 0
        """,
    )
    env = os.environ.copy()
    env["PATH"] = str(tools) + os.pathsep + env.get("PATH", "")
    env.pop("CSMITH", None)
    env.pop("CSMITH_INCLUDE", None)
    env.pop("FUZZ_SEED", None)
    env.pop("FUZZ_ITERATIONS", None)
    env.pop("FUZZ_TIMEOUT", None)
    return env, root / "fakeqcc", include


def run_runner(args, env=None):
    return subprocess.run(
        [sys.executable, str(RUNNER), *args],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
        env=env,
    )


class FuzzRunnerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="qcc-fuzz-test-"))

    def tearDown(self):
        for path in self.tmp.glob("qcc-fuzz-*"):
            if path.is_dir():
                shutil.rmtree(path, ignore_errors=True)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_requires_binary_csmith_and_headers(self):
        env, qcc, include = make_env(self.tmp)
        missing_binary = run_runner([str(self.tmp / "missing-qcc"), "--iterations", "1"], env)
        self.assertEqual(missing_binary.returncode, 2)
        self.assertIn("binary not found", missing_binary.stderr)

        missing_csmith = run_runner(
            [str(qcc), "--csmith", str(self.tmp / "missing-csmith"), "--include-dir", str(include), "--iterations", "1"],
            env,
        )
        self.assertEqual(missing_csmith.returncode, 2)
        self.assertIn("csmith not found", missing_csmith.stderr)

        missing_headers = run_runner(
            [str(qcc), "--include-dir", str(self.tmp / "missing-include"), "--iterations", "1"],
            env,
        )
        self.assertEqual(missing_headers.returncode, 2)
        self.assertIn("csmith headers not found", missing_headers.stderr)

        unknown_csmith = run_runner([str(qcc), "--include-dir", str(include), "--iterations", "1"], {**env, "PATH": "/nonexistent"})
        self.assertEqual(unknown_csmith.returncode, 2)
        self.assertIn("csmith not found", unknown_csmith.stderr)

    def test_distinguishes_valid_binary_and_compiler_errors(self):
        env, qcc, include = make_env(self.tmp)
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1000", "--iterations", "2"],
            env,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        combined = result.stdout + result.stderr
        self.assertIn("valid=1", combined)
        self.assertIn("errors=1", combined)
        self.assertIn("crashes=0", combined)
        self.assertIn("timeouts=0", combined)
        self.assertIn("invalid=0", combined)
        self.assertIn("cases=2", result.stdout)

    def test_crash_and_abort_are_classified_and_reported(self):
        env, qcc, include = make_env(self.tmp)
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1002", "--iterations", "2"],
            env,
        )
        self.assertEqual(result.returncode, 1)
        combined = result.stdout + result.stderr
        self.assertIn("crashes=2", combined)
        self.assertIn("kind=crash", combined)
        self.assertIn("signal=SIGSEGV", combined)
        self.assertIn("signal=SIGABRT", combined)
        self.assertIn("source=", combined)
        self.assertIn("reproduce=", combined)
        self.assertIn("--seed 1002", combined)
        self.assertIn("--iterations 1", combined)
        # The workdir is kept on failure and contains both generated sources.
        match = re.search(r"workdir=(\S+)", combined)
        self.assertIsNotNone(match)
        workdir = Path(match.group(1))
        self.assertTrue(workdir.is_dir())
        self.assertTrue((workdir / "cases" / "case_0000" / "source.c").is_file())
        self.assertTrue((workdir / "cases" / "case_0001" / "source.c").is_file())
        shutil.rmtree(workdir, ignore_errors=True)

    def test_timeout_is_classified_as_failure(self):
        env, qcc, include = make_env(self.tmp)
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1004", "--iterations", "1", "--timeout", "0.2"],
            env,
        )
        self.assertEqual(result.returncode, 1)
        combined = result.stdout + result.stderr
        self.assertIn("timeouts=1", combined)
        self.assertIn("kind=timeout", combined)
        match = re.search(r"workdir=(\S+)", combined)
        if match:
            shutil.rmtree(Path(match.group(1)), ignore_errors=True)

    def test_missing_or_invalid_binary_output_is_a_failure(self):
        env, qcc, include = make_env(self.tmp)
        for seed, detail in ((1005, "missing-output"), (1006, "not-elf")):
            result = run_runner(
                [str(qcc), "--include-dir", str(include), "--seed", str(seed), "--iterations", "1"],
                env,
            )
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            combined = result.stdout + result.stderr
            self.assertIn("invalid=1", combined)
            self.assertIn("kind=invalid-binary", combined)
            self.assertIn(f"detail={detail}", combined)
            match = re.search(r"workdir=(\S+)", combined)
            if match:
                shutil.rmtree(Path(match.group(1)), ignore_errors=True)

    def test_progress_bar_and_deterministic_seeds(self):
        env, qcc, include = make_env(self.tmp)
        log = self.tmp / "seeds.log"
        env["FAKE_CSMITH_LOG"] = str(log)
        args = [str(qcc), "--include-dir", str(include), "--seed", "5000", "--iterations", "3"]
        first = run_runner(args, env)
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        seeds = sorted(log.read_text().split())
        self.assertEqual(seeds, ["5000", "5001", "5002"])
        combined = first.stderr + first.stdout
        self.assertRegex(combined, r"\[\s*[#=-]+\s*\]\s+\d+%")
        self.assertIn("3/3", combined)
        self.assertIn("valid=3", combined)
        log.unlink()
        second = run_runner(args, env)
        self.assertEqual(second.returncode, 0)
        self.assertEqual(sorted(log.read_text().split()), seeds)

    def test_verbose_and_keep_preserve_workdir(self):
        env, qcc, include = make_env(self.tmp)
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1000", "--iterations", "2", "--verbose", "--keep"],
            env,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("case=0", result.stdout)
        self.assertIn("case=1", result.stdout)
        match = re.search(r"kept workdir: (\S+)", result.stdout)
        self.assertIsNotNone(match)
        workdir = Path(match.group(1))
        self.assertTrue((workdir / "cases" / "case_0000" / "source.c").is_file())
        shutil.rmtree(workdir, ignore_errors=True)

    def test_keep_records_per_case_stdout_and_stderr(self):
        env, qcc, include = make_env(self.tmp)
        env.pop("FUZZ_KEEP", None)
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1000", "--iterations", "2", "--keep"],
            env,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        match = re.search(r"kept workdir: (\S+)", result.stdout)
        self.assertIsNotNone(match)
        workdir = Path(match.group(1))
        valid_dir = workdir / "cases" / "case_0000"
        error_dir = workdir / "cases" / "case_0001"
        self.assertEqual((valid_dir / "stdout.log").read_text(), "fake qcc: stdout marker\n")
        self.assertEqual((valid_dir / "stderr.log").read_text(), "")
        self.assertEqual((error_dir / "stdout.log").read_text(), "fake qcc: stdout marker\n")
        self.assertIn("semantic failure", (error_dir / "stderr.log").read_text())
        self.assertTrue((valid_dir / "generator_stdout.log").is_file())
        self.assertTrue((valid_dir / "generator_stderr.log").is_file())
        shutil.rmtree(workdir, ignore_errors=True)

        env["FUZZ_KEEP"] = "1"
        env_result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1000", "--iterations", "1"],
            env,
        )
        self.assertEqual(env_result.returncode, 0, env_result.stdout + env_result.stderr)
        env_match = re.search(r"kept workdir: (\S+)", env_result.stdout)
        self.assertIsNotNone(env_match)
        env_workdir = Path(env_match.group(1))
        self.assertTrue((env_workdir / "cases" / "case_0000" / "stdout.log").is_file())
        shutil.rmtree(env_workdir, ignore_errors=True)

    def test_parallel_jobs_run_cases_concurrently(self):
        env, qcc, include = make_env(self.tmp)
        invalid_jobs = run_runner(
            [str(qcc), "--include-dir", str(include), "--jobs", "0", "--iterations", "1"],
            env,
        )
        self.assertEqual(invalid_jobs.returncode, 2)
        self.assertIn("--jobs must be at least 1", invalid_jobs.stderr)

        start = time.monotonic()
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "2000", "--iterations", "4",
             "--timeout", "0.5", "--jobs", "4"],
            env,
        )
        elapsed = time.monotonic() - start
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        combined = result.stdout + result.stderr
        self.assertIn("jobs=4", combined)
        self.assertIn("timeouts=4", combined)
        self.assertIn("4/4", combined)
        self.assertLess(elapsed, 4.5, "cases did not run in parallel")

    def test_jobs_environment_and_deterministic_failure_order(self):
        env, qcc, include = make_env(self.tmp)
        env["FUZZ_JOBS"] = "2"
        result = run_runner(
            [str(qcc), "--include-dir", str(include), "--seed", "1002", "--iterations", "2"],
            env,
        )
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        combined = result.stdout + result.stderr
        self.assertIn("jobs=2", combined)
        first_crash = combined.index("FAIL case=0")
        second_crash = combined.index("FAIL case=1")
        self.assertLess(first_crash, second_crash)

    def test_docs_describe_csmith_fuzzer(self):
        makefile = (REPO / "Makefile").read_text()
        self.assertIn("tools/run_fuzz.py ./qcc", makefile)
        self.assertIn("FUZZ_JOBS", makefile)
        docs = (REPO / "docs" / "testing.md").read_text()
        self.assertIn("Csmith", docs)
        self.assertIn("progress bar", docs)
        self.assertIn("--jobs", docs)


if __name__ == "__main__":
    unittest.main()
