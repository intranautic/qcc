#!/usr/bin/env python3
"""Run qcc's deterministic grammar-driven parser fuzz suite.

Valid generated programs are differential-tested against GCC.  Malformed
programs are fed to qcc's parser and must be rejected cleanly.
"""

import argparse
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile

from fuzz_generator import CATEGORIES, ProgramGenerator

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SEED = 20261222
DEFAULT_ITERATIONS = 40
DEFAULT_TIMEOUT = 10.0

SANITIZER_MARK = re.compile(
    r"(AddressSanitizer|LeakSanitizer|ThreadSanitizer|MemorySanitizer"
    r"|UndefinedBehaviorSanitizer|runtime error:|SUMMARY: UndefinedBehavior)")


class FuzzFailure(Exception):
    pass


def _run(cmd, timeout, cwd=None):
    proc = subprocess.Popen(
        cmd,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        stdout, stderr = proc.communicate()
        raise FuzzFailure("command timed out after %.1fs: %s" %
                          (timeout, " ".join(cmd)))
    return subprocess.CompletedProcess(cmd, proc.returncode, stdout, stderr)


def _check_output_clean(what, stdout, stderr):
    if SANITIZER_MARK.search(stdout) or SANITIZER_MARK.search(stderr):
        raise FuzzFailure("%s emitted sanitizer diagnostics" % what)


def run_valid_case(case, index, workdir, qcc, cc, timeout):
    sourcedir = os.path.join(workdir, "valid-%d" % index)
    os.makedirs(sourcedir, exist_ok=True)
    source = os.path.join(sourcedir, "case.c")
    qbin = os.path.join(sourcedir, "qcc-bin")
    gbin = os.path.join(sourcedir, "gcc-bin")
    with open(source, "w", encoding="utf-8") as f:
        f.write(case.source)

    gcc_compile = _run(
        [cc, "-std=c99", "-O0", source, "-o", gbin], timeout, cwd=sourcedir)
    if gcc_compile.returncode != 0:
        raise FuzzFailure("reference GCC compilation failed:\n%s" %
                          (gcc_compile.stdout + gcc_compile.stderr))
    _check_output_clean("GCC compile", gcc_compile.stdout, gcc_compile.stderr)

    qbe_compile = _run([qcc, source, "-o", qbin], timeout, cwd=sourcedir)
    _check_output_clean("qcc compile", qbe_compile.stdout, qbe_compile.stderr)
    if qbe_compile.returncode != 0:
        raise FuzzFailure("qcc compilation failed (exit %d):\n%s" %
                          (qbe_compile.returncode,
                           qbe_compile.stdout + qbe_compile.stderr))

    gcc_run = _run([gbin], timeout, cwd=sourcedir)
    _check_output_clean("GCC execution", gcc_run.stdout, gcc_run.stderr)
    qcc_run = _run([qbin], timeout, cwd=sourcedir)
    _check_output_clean("qcc binary execution", qcc_run.stdout, qcc_run.stderr)
    if gcc_run.returncode != qcc_run.returncode:
        raise FuzzFailure(
            "exit status mismatch: qcc=%d gcc=%d" %
            (qcc_run.returncode, gcc_run.returncode))
    if qcc_run.stdout != gcc_run.stdout:
        raise FuzzFailure(
            "stdout mismatch:\n--- qcc ---\n%s--- gcc ---\n%s" %
            (qcc_run.stdout, gcc_run.stdout))


def run_invalid_case(case, index, workdir, qcc, timeout):
    sourcedir = os.path.join(workdir, "invalid-%d" % index)
    os.makedirs(sourcedir, exist_ok=True)
    source = os.path.join(sourcedir, "case.c")
    with open(source, "w", encoding="utf-8") as f:
        f.write(case.source)

    proc = _run([qcc, "-fsyntax-only", source], timeout, cwd=sourcedir)
    _check_output_clean("qcc parser rejection", proc.stdout, proc.stderr)
    if proc.returncode < 0:
        raise FuzzFailure("qcc terminated by signal %d" % -proc.returncode)
    if proc.returncode == 0:
        raise FuzzFailure("qcc accepted malformed input")
    if "error:" not in proc.stderr:
        raise FuzzFailure("qcc rejected without a diagnostic:\n%s" %
                          (proc.stdout + proc.stderr))
    if proc.stdout:
        raise FuzzFailure("qcc rejection wrote to stdout:\n%s" % proc.stdout)
    leftovers = []
    for name in os.listdir(sourcedir):
        if name != "case.c":
            leftovers.append(name)
    if leftovers:
        raise FuzzFailure("rejection left output files: %s" %
                          ", ".join(sorted(leftovers)))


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
    return parser.parse_args(argv)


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
                try:
                    if kind == "valid":
                        run_valid_case(case, index, workdir, qcc, args.cc,
                                       args.timeout)
                    else:
                        run_invalid_case(case, index, workdir, qcc,
                                         args.timeout)
                except FuzzFailure as exc:
                    print("qcc fuzz: FAIL seed=%d case=%d category=%s kind=%s: %s" %
                          (args.seed, index, case.category, kind, exc))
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
