#!/usr/bin/env python3
"""Build qcc with ASan/UBSan and run the unit, frontend, negative and e2e suites."""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INCLUDE = os.path.join(REPO, "include")
SOURCES = sorted(str(p) for p in Path(REPO, "src").glob("*.c"))
UNIT_TESTS = [
    "test_config", "test_codegen", "test_error", "test_hashmap",
    "test_ir_emit", "test_llir",
    "test_optimize", "test_ast", "test_lexer", "test_logger", "test_parser",
    "test_source", "test_symbol", "test_token",
]
CFLAGS = [
    "-D_DEFAULT_SOURCE", "-I", INCLUDE, "-std=c99", "-g", "-O1",
    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
]
TIMEOUT = 180


def run(cmd, cwd=REPO, env=None, timeout=TIMEOUT):
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True,
                          text=True, timeout=timeout)
    if proc.returncode != 0:
        raise RuntimeError(
            "command failed (%d): %s\nstdout:\n%s\nstderr:\n%s"
            % (proc.returncode, " ".join(cmd), proc.stdout, proc.stderr))
    return proc


def main():
    san_env = os.environ.copy()
    san_env.update({
        "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
        "LSAN_OPTIONS": "detect_leaks=0",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
    })
    with tempfile.TemporaryDirectory(prefix="qcc-sanitize-") as root:
        objdir = os.path.join(root, "obj")
        os.makedirs(objdir)
        print("sanitize: compiling %d sources" % len(SOURCES))
        objects = []
        for source in SOURCES:
            obj = os.path.join(objdir, Path(source).stem + ".o")
            run(["cc"] + CFLAGS + ["-c", source, "-o", obj])
            objects.append(obj)
        probe_objects = [obj for obj in objects
                         if os.path.basename(obj) != "main.o"]

        qcc = os.path.join(root, "qcc")
        run(["cc"] + CFLAGS + objects + ["-o", qcc])
        unitdir = os.path.join(root, "build")
        os.makedirs(unitdir)
        pp_dump = os.path.join(unitdir, "pp_dump")
        run(["cc"] + CFLAGS + [os.path.join(REPO, "tests", "pp_dump.c")] +
            probe_objects + ["-o", pp_dump])

        for name in UNIT_TESTS:
            probe = os.path.join(unitdir, name)
            run(["cc"] + CFLAGS + [os.path.join(REPO, "tests", name + ".c")] +
                probe_objects + ["-o", probe])
            print("sanitize: unit %s" % name)
            run([probe], env=san_env)

        build_env = san_env.copy()
        build_env["QCC_BUILD_DIR"] = root
        print("sanitize: frontend diagnostics")
        run([sys.executable, "tools/run_tests.py"], env=build_env)
        print("sanitize: negative fixtures")
        run([sys.executable, "tools/run_negative.py"], env=build_env)
        print("sanitize: multi-TU fixtures")
        run([sys.executable, "tools/run_multi.py"], env=build_env)
        print("sanitize: end-to-end fixtures")
        run([sys.executable, "tools/run_e2e.py"], env=build_env)
        print("sanitize: ok")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, subprocess.TimeoutExpired) as error:
        print("sanitize: %s" % error, file=sys.stderr)
        sys.exit(1)
