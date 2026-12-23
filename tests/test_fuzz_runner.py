import os
import stat
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNNER = os.path.join(REPO, "tools", "run_fuzz.py")
QCC = os.path.join(REPO, "qcc")
sys.path.insert(0, os.path.join(REPO, "tools"))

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


if __name__ == "__main__":
    unittest.main()
