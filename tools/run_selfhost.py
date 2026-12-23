#!/usr/bin/env python3
"""Two-stage self-hosting validation for qcc.

Stage 1 (the built compiler) compiles every src/*.c translation unit into
stage-2 objects, which are linked into a stage-2 compiler.  Stage 2 then
compiles all sources again into stage 3, and stage 3 compiles and runs a smoke
program.  The _DEFAULT_SOURCE wrapper is needed because qcc deliberately does
not forward host-specific -D flags to its frontend.
"""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.environ.get("QCC_BUILD_DIR", REPO)
QCC = os.path.join(BUILD, "qcc")
INCLUDE = os.path.join(REPO, "include")
SOURCES = sorted(str(p) for p in Path(REPO, "src").glob("*.c"))
TIMEOUT = 120


def run(cmd, cwd=REPO, env=None, timeout=TIMEOUT):
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True,
                          text=True, timeout=timeout)
    if proc.returncode != 0:
        raise RuntimeError(
            "command failed (%d): %s\nstdout:\n%s\nstderr:\n%s"
            % (proc.returncode, " ".join(cmd), proc.stdout, proc.stderr))
    return proc


def compile_stage(compiler, root, stage, env=None):
    wrappers = os.path.join(root, stage, "wrappers")
    objects = os.path.join(root, stage, "objects")
    os.makedirs(wrappers, exist_ok=True)
    os.makedirs(objects, exist_ok=True)
    obj_paths = []
    for source in SOURCES:
        stem = Path(source).stem
        wrapper = os.path.join(wrappers, stem + ".c")
        with open(wrapper, "w", encoding="utf-8") as handle:
            handle.write("#define _DEFAULT_SOURCE\n")
            handle.write('#include "%s"\n' %
                         os.path.relpath(os.path.abspath(source), wrappers))
        obj = os.path.join(objects, stem + ".o")
        run([compiler, "-I", INCLUDE, "-c", wrapper, "-o", obj], env=env)
        obj_paths.append(obj)
    binary = os.path.join(root, stage, "qcc")
    run(["cc"] + obj_paths + ["-o", binary], env=env)
    if not os.path.isfile(binary):
        raise RuntimeError("stage binary was not produced: " + binary)
    return binary


def main():
    if not os.path.isfile(QCC):
        print("selfhost: missing compiler: %s" % QCC, file=sys.stderr)
        return 1
    if not SOURCES:
        print("selfhost: no source files found", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="qcc-selfhost-") as root:
        env = os.environ.copy()
        if os.environ.get("QCC_BUNDLED") == "yes":
            bundled_qbe = os.path.join(BUILD, "qcc-qbe")
            if not os.path.isfile(bundled_qbe):
                print("selfhost: missing bundled backend: %s" % bundled_qbe,
                      file=sys.stderr)
                return 1
            bindir = os.path.join(root, "bin")
            os.makedirs(bindir)
            qbe_link = os.path.join(bindir, "qbe")
            try:
                os.symlink(os.path.abspath(bundled_qbe), qbe_link)
            except OSError:
                shutil.copy2(bundled_qbe, qbe_link)
            env["PATH"] = bindir + os.pathsep + env.get("PATH", "")
        print("selfhost: stage1 -> stage2 (%d sources)" % len(SOURCES))
        stage2 = compile_stage(QCC, root, "stage2", env=env)
        print("selfhost: stage2 -> stage3 (%d sources)" % len(SOURCES))
        stage3 = compile_stage(stage2, root, "stage3", env=env)

        smoke_src = os.path.join(root, "smoke.c")
        smoke_bin = os.path.join(root, "smoke")
        with open(smoke_src, "w", encoding="utf-8") as handle:
            handle.write(
                "#include <stdio.h>\n"
                "int main(void) {\n"
                "  printf(\"stage3 ok\\n\");\n"
                "  return 0;\n"
                "}\n")
        run([stage3, smoke_src, "-o", smoke_bin], env=env)
        smoke = run([smoke_bin], env=env)
        if smoke.stdout != "stage3 ok\n":
            raise RuntimeError(
                "stage3 smoke output mismatch: %r" % smoke.stdout)
        version = run([stage3, "--version"], env=env).stdout.strip()
        print("selfhost: ok (%s)" % version)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, subprocess.TimeoutExpired) as error:
        print("selfhost: %s" % error, file=sys.stderr)
        sys.exit(1)
