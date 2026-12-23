import os
import subprocess
import sys
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNNER = os.path.join(REPO, "tools", "run_fuzz.py")
QCC = os.path.join(REPO, "qcc")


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


if __name__ == "__main__":
    unittest.main()
