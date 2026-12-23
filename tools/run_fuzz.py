#!/usr/bin/env python3
"""Run qcc's deterministic grammar-driven parser fuzz suite.

Valid generated programs are differential-tested against GCC.  Malformed
programs must be rejected cleanly, while generally mutated inputs must be
handled gracefully (clean accept or clean reject).
"""

import argparse
from dataclasses import dataclass, field
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from fuzz_generator import CATEGORIES, ProgramGenerator

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SEED = 20261222
DEFAULT_ITERATIONS = 40
DEFAULT_TIMEOUT = 10.0

SANITIZER_MARK = re.compile(
    r"(AddressSanitizer|LeakSanitizer|ThreadSanitizer|MemorySanitizer"
    r"|UndefinedBehaviorSanitizer|runtime error:|SUMMARY: UndefinedBehavior)")

FAILURE_CLASSES = (
    "gcc-reject",
    "qcc-reject",
    "qcc-timeout",
    "qcc-signal",
    "sanitizer",
    "leftover-files",
    "exit-mismatch",
    "stdout-mismatch",
    "qcc-accepted",
    "diagnostic-missing",
)


class FuzzFailure(Exception):
    """Legacy exception retained for compatibility with older callers."""


@dataclass
class FuzzInput:
    source: str
    category: str
    kind: str
    iteration: int
    case_index: int
    mutation_index: int = -1
    origin: str = "generated"
    base_hash: str = ""
    operator: str = ""
    description: str = ""
    tags: tuple = ()
    metadata: dict = field(default_factory=dict)


@dataclass(frozen=True)
class FailureInfo:
    kind: str
    failure_class: str
    detail: str
    signature: str
    message: str


@dataclass
class CaseOutcome:
    input: FuzzInput
    passed: bool
    failure: FailureInfo | None
    workdir: str | None = None
    artifact: str | None = None


@dataclass(frozen=True)
class RunResult:
    returncode: int | None
    stdout: str
    stderr: str
    timed_out: bool
    signaled: bool
    phase: str


def _collapse(text):
    return re.sub(r"\s+", " ", text.strip())


def _sanitizer_detail(output):
    lines = output.splitlines()
    name = ""
    summary = ""
    for line in lines:
        match = SANITIZER_MARK.search(line)
        if match and not name:
            name = match.group(1).rstrip(":")
            if name == "runtime error":
                name = "UndefinedBehaviorSanitizer"
        cleaned = _collapse(re.sub(r"==\d+==", "", line))
        if cleaned and not summary and (
                match or "ERROR:" in line or "SUMMARY:" in line):
            summary = cleaned
    if summary and name and not summary.startswith(name):
        return "%s: %s" % (name, summary)
    if summary:
        return summary
    if name:
        return name
    return "sanitizer-diagnostic"


def normalize_error_detail(stderr):
    """Normalize compiler diagnostics to a stable signature detail."""
    if not stderr:
        return ""
    lines = stderr.splitlines()
    for line in lines:
        index = line.find("error:")
        if index >= 0:
            detail = _collapse(line[index + len("error:"):])
            if detail:
                return detail
    for line in lines:
        if SANITIZER_MARK.search(line):
            return _sanitizer_detail(stderr)
    for line in lines:
        if line.strip():
            return _collapse(line)
    return ""


def signature_for(kind, failure_class, detail):
    return "%s:%s:%s" % (kind, failure_class, detail)


def make_failure(kind, failure_class, detail, message):
    detail = detail or failure_class
    if failure_class in ("gcc-reject", "qcc-reject", "qcc-accepted",
                         "diagnostic-missing"):
        if "\n" in detail or "error:" in detail:
            normalized = normalize_error_detail(detail)
            if normalized:
                detail = normalized
        detail = _collapse(detail)
    elif failure_class == "sanitizer" and (
            "\n" in detail or SANITIZER_MARK.search(detail)):
        detail = _sanitizer_detail(detail)
    else:
        detail = _collapse(detail)
    if not detail:
        detail = failure_class
    signature = signature_for(kind, failure_class, detail)
    return FailureInfo(kind, failure_class, detail, signature, message)


def _run(cmd, timeout, cwd=None, env=None, cancel=None, phase="run"):
    proc = subprocess.Popen(
        cmd,
        cwd=cwd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )

    def _kill_and_drain():
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        return proc.communicate()

    if cancel is None:
        try:
            stdout, stderr = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            stdout, stderr = _kill_and_drain()
            return RunResult(None, stdout, stderr, True, False, phase)
        return RunResult(proc.returncode, stdout, stderr, False,
                         proc.returncode < 0, phase)

    deadline = time.monotonic() + timeout
    while proc.poll() is None:
        if cancel():
            stdout, stderr = _kill_and_drain()
            return RunResult(None, stdout, stderr, False, False, "cancelled")
        if time.monotonic() >= deadline:
            stdout, stderr = _kill_and_drain()
            return RunResult(None, stdout, stderr, True, False, phase)
        time.sleep(0.01)
    stdout, stderr = proc.communicate()
    return RunResult(proc.returncode, stdout, stderr, False,
                     proc.returncode < 0, phase)


def _signal_name(returncode):
    number = -returncode if returncode is not None and returncode < 0 else 0
    try:
        return signal.Signals(number).name
    except ValueError:
        return "signal-%d" % number


def _process_failure(case, result, message, timeout_class="qcc-timeout",
                     signal_class="qcc-signal"):
    if result.timed_out:
        return make_failure(case.kind, timeout_class, result.phase,
                            message % ("timed out after %s" % result.phase))
    if result.signaled:
        detail = "%s:%s" % (_signal_name(result.returncode), result.phase)
        return make_failure(case.kind, signal_class, detail,
                            message % ("terminated by signal %s" % detail))
    return None


def _check_sanitizer(case, what, result):
    combined = (result.stdout or "") + (result.stderr or "")
    if SANITIZER_MARK.search(combined):
        detail = _sanitizer_detail(combined)
        return make_failure(
            case.kind, "sanitizer", detail,
            "%s emitted sanitizer diagnostics:\n%s" % (what, combined))
    return None


def _new_case_dir(workdir, case):
    os.makedirs(workdir, exist_ok=True)
    base = "%s-%d-%d-%d" % (
        case.kind, case.iteration, case.case_index, case.mutation_index)
    candidate = os.path.join(workdir, base)
    suffix = 1
    while os.path.exists(candidate):
        candidate = os.path.join(workdir, "%s-%d" % (base, suffix))
        suffix += 1
    os.makedirs(candidate)
    return candidate


def _leftovers(case_dir):
    return sorted(name for name in os.listdir(case_dir) if name != "case.c")


def _outcome_fail(case, failure, case_dir):
    return CaseOutcome(case, False, failure, case_dir, None)


def _outcome_pass(case, case_dir):
    return CaseOutcome(case, True, None, case_dir, None)


def _write_case(case_dir, source):
    source_path = os.path.join(case_dir, "case.c")
    with open(source_path, "w", encoding="utf-8") as handle:
        handle.write(source)
    return source_path


def _first_diff_line(first, second):
    first_lines = first.splitlines()
    second_lines = second.splitlines()
    for index in range(max(len(first_lines), len(second_lines))):
        left = first_lines[index] if index < len(first_lines) else None
        right = second_lines[index] if index < len(second_lines) else None
        if left != right:
            return index
    return len(first_lines)


def run_valid_case(case, workdir, qcc, cc, timeout, env=None):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    gbin = os.path.join(case_dir, "gcc-bin")
    qbin = os.path.join(case_dir, "qcc-bin")

    gcc_compile = _run(
        [cc, "-std=c99", "-O0", source, "-o", gbin],
        timeout, cwd=case_dir, env=env, phase="gcc-compile")
    failure = _process_failure(
        case, gcc_compile,
        "reference GCC compilation: %s", "gcc-reject", "gcc-reject")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "GCC compile", gcc_compile)
    if failure:
        return _outcome_fail(case, failure, case_dir)
    if gcc_compile.returncode != 0:
        detail = gcc_compile.stderr or gcc_compile.stdout
        failure = make_failure(
            case.kind, "gcc-reject", detail,
            "reference GCC compilation failed:\n%s" % detail)
        return _outcome_fail(case, failure, case_dir)

    qcc_compile = _run(
        [qcc, source, "-o", qbin], timeout, cwd=case_dir, env=env,
        phase="qcc-compile")
    failure = _process_failure(
        case, qcc_compile, "qcc compilation: %s")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "qcc compile", qcc_compile)
    if failure:
        return _outcome_fail(case, failure, case_dir)
    if qcc_compile.returncode != 0:
        detail = qcc_compile.stderr or qcc_compile.stdout
        failure = make_failure(
            case.kind, "qcc-reject", detail,
            "qcc compilation failed (exit %d):\n%s%s" %
            (qcc_compile.returncode, qcc_compile.stdout, qcc_compile.stderr))
        return _outcome_fail(case, failure, case_dir)

    gcc_run = _run(
        [gbin], timeout, cwd=case_dir, env=env, phase="gcc-run")
    failure = _process_failure(
        case, gcc_run, "reference GCC execution: %s", "gcc-reject",
        "gcc-reject")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "GCC execution", gcc_run)
    if failure:
        return _outcome_fail(case, failure, case_dir)

    qcc_run = _run(
        [qbin], timeout, cwd=case_dir, env=env, phase="qcc-run")
    failure = _process_failure(
        case, qcc_run, "qcc binary execution: %s")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "qcc binary execution", qcc_run)
    if failure:
        return _outcome_fail(case, failure, case_dir)

    if gcc_run.returncode != qcc_run.returncode:
        failure = make_failure(
            case.kind, "exit-mismatch", "exit:line-0",
            "exit status mismatch: qcc=%d gcc=%d" %
            (qcc_run.returncode, gcc_run.returncode))
        return _outcome_fail(case, failure, case_dir)
    if qcc_run.stdout != gcc_run.stdout:
        index = _first_diff_line(qcc_run.stdout, gcc_run.stdout)
        failure = make_failure(
            case.kind, "stdout-mismatch", "stdout:line-%d" % index,
            "stdout mismatch:\n--- qcc ---\n%s--- gcc ---\n%s" %
            (qcc_run.stdout, gcc_run.stdout))
        return _outcome_fail(case, failure, case_dir)
    return _outcome_pass(case, case_dir)


def run_invalid_case(case, workdir, qcc, timeout, env=None):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    proc = _run(
        [qcc, "-fsyntax-only", source], timeout, cwd=case_dir, env=env,
        phase="qcc-syntax")
    failure = _process_failure(
        case, proc, "qcc parser rejection: %s")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "qcc parser rejection", proc)
    if failure:
        return _outcome_fail(case, failure, case_dir)
    leftovers = _leftovers(case_dir)
    if leftovers:
        failure = make_failure(
            case.kind, "leftover-files", leftovers[0],
            "rejection left output files: %s" % ", ".join(leftovers))
        return _outcome_fail(case, failure, case_dir)
    if proc.returncode == 0:
        failure = make_failure(
            case.kind, "qcc-accepted", "accepted-malformed-input",
            "qcc accepted malformed input")
        return _outcome_fail(case, failure, case_dir)
    if "error:" not in proc.stderr:
        detail = normalize_error_detail(proc.stderr) or "no-error-diagnostic"
        failure = make_failure(
            case.kind, "diagnostic-missing", detail,
            "qcc rejected without a diagnostic:\n%s%s" %
            (proc.stdout, proc.stderr))
        return _outcome_fail(case, failure, case_dir)
    if proc.stdout:
        failure = make_failure(
            case.kind, "diagnostic-missing", "unexpected-stdout",
            "qcc rejection wrote to stdout:\n%s" % proc.stdout)
        return _outcome_fail(case, failure, case_dir)
    return _outcome_pass(case, case_dir)


def run_mutated_case(case, workdir, qcc, timeout, env=None):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    proc = _run(
        [qcc, "-fsyntax-only", source], timeout, cwd=case_dir, env=env,
        phase="qcc-syntax")
    failure = _process_failure(
        case, proc, "qcc mutated input handling: %s")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "qcc mutated input handling", proc)
    if failure:
        return _outcome_fail(case, failure, case_dir)
    leftovers = _leftovers(case_dir)
    if leftovers:
        failure = make_failure(
            case.kind, "leftover-files", leftovers[0],
            "mutated input handling left output files: %s" %
            ", ".join(leftovers))
        return _outcome_fail(case, failure, case_dir)
    if proc.stdout:
        failure = make_failure(
            case.kind, "diagnostic-missing", "unexpected-stdout",
            "mutated input handling wrote to stdout:\n%s" % proc.stdout)
        return _outcome_fail(case, failure, case_dir)
    if proc.returncode == 0:
        return _outcome_pass(case, case_dir)
    if "error:" not in proc.stderr:
        detail = normalize_error_detail(proc.stderr) or "no-error-diagnostic"
        failure = make_failure(
            case.kind, "diagnostic-missing", detail,
            "qcc rejected mutated input without a diagnostic:\n%s%s" %
            (proc.stdout, proc.stderr))
        return _outcome_fail(case, failure, case_dir)
    return _outcome_pass(case, case_dir)


def _env_number(name, default, cast):
    raw = os.environ.get(name)
    if raw is None or raw == "":
        return default
    try:
        return cast(raw)
    except ValueError:
        raise SystemExit("qcc fuzz: invalid %s=%r" % (name, raw))


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Run qcc's grammar-driven parser fuzz suite.")
    parser.add_argument(
        "--seed", type=int,
        default=_env_number("FUZZ_SEED", DEFAULT_SEED, int))
    parser.add_argument(
        "--iterations", type=int,
        default=_env_number("FUZZ_ITERATIONS", DEFAULT_ITERATIONS, int))
    parser.add_argument(
        "--timeout", type=float,
        default=_env_number("FUZZ_TIMEOUT", DEFAULT_TIMEOUT, float))
    parser.add_argument("--qcc", default=None)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--replay", type=int, default=None)
    parser.add_argument("--keep", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    return parser.parse_args(argv)


def _build_env(assignments):
    if not assignments:
        return None
    env = os.environ.copy()
    for item in assignments:
        if "=" not in item:
            raise SystemExit("qcc fuzz: invalid --env %r" % item)
        name, value = item.split("=", 1)
        env[name] = value
    return env


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    build_dir = os.environ.get("QCC_BUILD_DIR", REPO)
    qcc = args.qcc or os.path.join(build_dir, "qcc")
    if args.iterations < 0:
        print("qcc fuzz: --iterations must be nonnegative", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("qcc fuzz: --timeout must be positive", file=sys.stderr)
        return 2
    if args.replay is not None:
        if args.replay < 0 or args.replay >= max(args.iterations, 1):
            print("qcc fuzz: --replay must be within the iteration range",
                  file=sys.stderr)
            return 2
        indices = [args.replay]
    else:
        indices = list(range(args.iterations))
    env = _build_env(args.env)

    generator = ProgramGenerator(args.seed)
    workdir = tempfile.mkdtemp(prefix="qcc-fuzz-")
    success = False
    total_cases = 0
    try:
        for index in indices:
            category = CATEGORIES[index % len(CATEGORIES)]
            valid = generator.valid_case(index, category)
            invalid = generator.invalid_case(index, valid.source)
            cases = (("valid", valid), ("invalid", invalid))
            for kind, case in cases:
                total_cases += 1
                if args.verbose:
                    print("fuzz: seed=%d case=%d category=%s kind=%s" %
                          (args.seed, index, case.category, kind))
                input_case = FuzzInput(
                    source=case.source, category=case.category, kind=kind,
                    iteration=index, case_index=index, mutation_index=-1,
                    tags=case.tags, operator=case.operator)
                if kind == "valid":
                    outcome = run_valid_case(
                        input_case, workdir, qcc, args.cc, args.timeout, env)
                else:
                    outcome = run_invalid_case(
                        input_case, workdir, qcc, args.timeout, env)
                if not outcome.passed:
                    failure = outcome.failure
                    print("qcc fuzz: FAIL seed=%d case=%d category=%s kind=%s: %s" %
                          (args.seed, index, case.category, kind,
                           failure.message if failure else "failed"))
                    print("--- source ---")
                    print(case.source)
                    print("--- end source ---")
                    print("reproduce: python3 tools/run_fuzz.py --seed %d "
                          "--iterations %d --replay %d --qcc %s --cc %s" %
                          (args.seed, max(args.iterations, index + 1), index,
                           qcc, args.cc))
                    print("artifacts: %s" % workdir)
                    return 1
            if args.replay is None and args.iterations and \
                    (index + 1) % 10 == 0:
                print("fuzz: seed=%d progress=%d/%d" %
                      (args.seed, index + 1, args.iterations))
        success = True
        print("fuzz: ok (seed=%d, iterations=%d, cases=%d)" %
              (args.seed, len(indices), total_cases))
        return 0
    finally:
        if success and not args.keep:
            shutil.rmtree(workdir, ignore_errors=True)
        else:
            print("fuzz: workdir kept at %s" % workdir)


if __name__ == "__main__":
    sys.exit(main())
