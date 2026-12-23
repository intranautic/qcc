#!/usr/bin/env python3
"""Build qcc with ASan/UBSan and run a bounded fuzz campaign."""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
INCLUDE = os.path.join(REPO, "include")
SOURCES = sorted(str(path) for path in Path(REPO, "src").glob("*.c"))
CFLAGS = [
    "-D_DEFAULT_SOURCE", "-I", INCLUDE, "-std=c99", "-g", "-O1",
    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
]
COMPILE_TIMEOUT = 180


def _env_value(name):
    value = os.environ.get(name)
    return value if value not in (None, "") else None


def _parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Build qcc with AddressSanitizer + UndefinedBehaviorSanitizer "
                    "and run a bounded tools/run_fuzz.py campaign.")
    parser.add_argument(
        "--iterations", type=int,
        default=int(_env_value("FUZZ_ITERATIONS") or 8),
        help="fuzz iterations (default: FUZZ_ITERATIONS or 8)")
    parser.add_argument(
        "--seed", type=int, default=(
            int(_env_value("FUZZ_SEED")) if _env_value("FUZZ_SEED") else None),
        help="fuzz seed (default: FUZZ_SEED or runner default)")
    parser.add_argument(
        "--timeout", type=float, default=(
            float(_env_value("FUZZ_TIMEOUT"))
            if _env_value("FUZZ_TIMEOUT") else None),
        help="per-command timeout (default: FUZZ_TIMEOUT or runner default)")
    parser.add_argument(
        "--category", default=_env_value("FUZZ_CATEGORY"),
        help="comma-separated categories (default: FUZZ_CATEGORY or all)")
    parser.add_argument(
        "--cc", default=os.environ.get("CC", "gcc"),
        help="reference C compiler passed to the fuzz runner")
    args, extra = parser.parse_known_args(argv)
    return args, extra


def _compile(qcc, env, flags):
    objdir = os.path.join(os.path.dirname(qcc), "obj")
    os.makedirs(objdir)
    print("fuzz-sanitize: compiling %d sources" % len(SOURCES))
    objects = []
    for source in SOURCES:
        obj = os.path.join(objdir, Path(source).stem + ".o")
        proc = subprocess.run(
            ["cc"] + flags + ["-c", source, "-o", obj],
            cwd=REPO, env=env, capture_output=True, text=True,
            timeout=COMPILE_TIMEOUT)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout)
            sys.stderr.write(proc.stderr)
            raise RuntimeError("failed to compile %s" % source)
        objects.append(obj)
    proc = subprocess.run(
        ["cc"] + flags + objects + ["-o", qcc],
        cwd=REPO, env=env, capture_output=True, text=True,
        timeout=COMPILE_TIMEOUT)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise RuntimeError("failed to link sanitizer qcc")


def main(argv=None):
    args, extra = _parse_args(sys.argv[1:] if argv is None else argv)
    env = os.environ.copy()
    env.update({
        "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
        "LSAN_OPTIONS": "detect_leaks=0",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
    })
    with tempfile.TemporaryDirectory(prefix="qcc-fuzz-sanitize-") as root:
        qcc = os.path.join(root, "qcc")
        bundled_qbe = os.path.join(BUILD, "qcc-qbe")
        use_bundled = (os.path.isfile(bundled_qbe) and
                       os.access(bundled_qbe, os.X_OK))
        flags = list(CFLAGS)
        if use_bundled:
            flags.append("-DQCC_BUNDLED_QBE")
        _compile(qcc, env, flags)
        if use_bundled:
            qbe_link = os.path.join(root, "qcc-qbe")
            try:
                os.symlink(os.path.abspath(bundled_qbe), qbe_link)
            except OSError:
                shutil.copy2(bundled_qbe, qbe_link)
        cmd = [
            sys.executable, "tools/run_fuzz.py",
            "--qcc", qcc,
            "--cc", args.cc,
            "--iterations", str(args.iterations),
        ]
        if args.seed is not None:
            cmd.extend(["--seed", str(args.seed)])
        if args.timeout is not None:
            cmd.extend(["--timeout", str(args.timeout)])
        if args.category:
            cmd.extend(["--category", args.category])
        cmd.extend(extra)
        print("fuzz-sanitize: %s" % " ".join(cmd))
        proc = subprocess.run(cmd, cwd=REPO, env=env)
        return proc.returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, subprocess.TimeoutExpired) as error:
        print("fuzz-sanitize: %s" % error, file=sys.stderr)
        sys.exit(1)
