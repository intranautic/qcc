#!/usr/bin/env python3
"""Grammar-driven fuzzer for a compiler binary.

Usage: python3 tools/run_fuzz.py <binary> <grammar.g4> [options]

The fuzzer takes only the program under test and an ANTLR grammar as its
inputs. Grammarinator processes the grammar and generates random programs;
the fuzzer runs the binary on each generated program and compares its
acceptance with a reference C compiler, reports conformance mismatches,
crashes, hangs, and sanitizer diagnostics. Normal diagnostics are expected
when both compilers reject an invalid generated program and are not failures.
"""

import argparse
import os
import random
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

DEFAULT_ITERATIONS = 40
DEFAULT_TIMEOUT = 10.0
DEFAULT_MAX_DEPTH = 20
SANITIZER_RE = re.compile(
    r"(AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer|"
    r"ThreadSanitizer|MemorySanitizer|runtime error:|SUMMARY: .*Sanitizer)"
)


def default_seed():
    return random.randrange(0, 1 << 31)


def env_int(name, default):
    value = os.environ.get(name)
    if not value:
        return default
    try:
        return int(value)
    except ValueError:
        return default


def env_float(name, default):
    value = os.environ.get(name)
    if not value:
        return default
    try:
        return float(value)
    except ValueError:
        return default


def find_tool(name):
    """Find a Grammarinator console script, preferring the active Python."""
    sibling = Path(sys.executable).resolve().with_name(name)
    if sibling.is_file() and os.access(str(sibling), os.X_OK):
        return str(sibling)
    found = shutil.which(name)
    if found:
        return found
    return None


def run_process(cmd, timeout, cwd=None, env=None):
    """Run a process in its own process group and kill the group on timeout."""
    try:
        proc = subprocess.Popen(
            cmd,
            cwd=cwd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            errors="replace",
            start_new_session=True,
        )
    except OSError as exc:
        return {"returncode": None, "stdout": "", "stderr": str(exc), "timed_out": False, "signaled": False, "spawn_error": True}
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
        timed_out = False
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
        try:
            stdout, stderr = proc.communicate(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            stdout, stderr = proc.communicate()
        timed_out = True
    return {
        "returncode": proc.returncode,
        "stdout": stdout or "",
        "stderr": stderr or "",
        "timed_out": timed_out,
        "signaled": proc.returncode is not None and proc.returncode < 0,
        "spawn_error": False,
    }


def resolve_binary(binary):
    if os.path.sep in binary or (os.path.altsep and os.path.altsep in binary):
        return os.path.abspath(binary)
    found = shutil.which(binary)
    return found or binary


def first_line(text):
    for line in text.splitlines():
        line = line.strip()
        if line:
            return line[:300]
    return ""


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Generate random programs from a grammar with Grammarinator and run a binary on them."
    )
    parser.add_argument("binary", help="compiler binary to fuzz")
    parser.add_argument("grammar", help="ANTLR4 .g4 grammar describing the input language")
    parser.add_argument("--seed", type=int, default=env_int("FUZZ_SEED", default_seed()))
    parser.add_argument("--cc", default=os.environ.get("CC") or "gcc",
                        help="reference standard C compiler used as the conformance oracle")
    parser.add_argument("--iterations", type=int, default=env_int("FUZZ_ITERATIONS", DEFAULT_ITERATIONS))
    parser.add_argument("--timeout", type=float, default=env_float("FUZZ_TIMEOUT", DEFAULT_TIMEOUT))
    parser.add_argument("--max-depth", type=int, default=env_int("FUZZ_MAX_DEPTH", DEFAULT_MAX_DEPTH))
    parser.add_argument("--keep", action="store_true", help="keep temporary grammar and generated cases")
    parser.add_argument("--verbose", action="store_true", help="print each generated case")
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.iterations < 1:
        print("qcc fuzz: --iterations must be at least 1", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("qcc fuzz: --timeout must be positive", file=sys.stderr)
        return 2
    if args.max_depth < 1:
        print("qcc fuzz: --max-depth must be at least 1", file=sys.stderr)
        return 2

    grammar_path = Path(args.grammar)
    if not grammar_path.is_file():
        print(f"qcc fuzz: grammar not found: {args.grammar}", file=sys.stderr)
        return 2
    grammar_path = grammar_path.resolve()

    binary = resolve_binary(args.binary)
    if os.path.sep in binary and not os.path.isfile(binary):
        print(f"qcc fuzz: binary not found: {args.binary}", file=sys.stderr)
        return 2

    process_tool = find_tool("grammarinator-process")
    generate_tool = find_tool("grammarinator-generate")
    if not process_tool or not generate_tool:
        missing = "grammarinator-process" if not process_tool else "grammarinator-generate"
        print(
            f"qcc fuzz: {missing} not found; install Grammarinator (pip install grammarinator)",
            file=sys.stderr,
        )
        return 2

    reference_cc = shutil.which(args.cc) or (args.cc if os.path.isfile(args.cc) else None)
    if not reference_cc:
        print(f"qcc fuzz: reference compiler not found: {args.cc}", file=sys.stderr)
        return 2

    workdir = Path(tempfile.mkdtemp(prefix="qcc-fuzz-"))
    grammar_out = workdir / "grammar"
    grammar_out.mkdir()
    cases_dir = workdir / "cases"
    cases_dir.mkdir()
    objects_dir = workdir / "objects"
    objects_dir.mkdir()
    grammar_name = grammar_path.stem
    generator_name = f"{grammar_name}Generator"

    print(
        f"qcc fuzz: binary={binary} grammar={grammar_path} cc={reference_cc} seed={args.seed} "
        f"iterations={args.iterations} timeout={args.timeout:g} max_depth={args.max_depth}"
    )

    processed = run_process(
        [process_tool, str(grammar_path), "-o", str(grammar_out), "--no-actions"],
        timeout=max(60.0, args.timeout),
        cwd=str(workdir),
    )
    if processed["spawn_error"] or processed["timed_out"] or processed["returncode"] != 0:
        print("qcc fuzz: grammar processing failed", file=sys.stderr)
        if processed["stderr"]:
            print(processed["stderr"], file=sys.stderr, end="" if processed["stderr"].endswith("\n") else "\n")
        if not args.keep:
            shutil.rmtree(workdir, ignore_errors=True)
        return 2

    accepted = 0
    rejected = 0
    failures = 0

    for index in range(args.iterations):
        case_seed = args.seed + index
        source_path = cases_dir / f"case_{index:04d}.c"
        generated = run_process(
            [
                generate_tool,
                f"{generator_name}.{generator_name}",
                "--sys-path",
                str(grammar_out),
                "-s",
                "grammarinator.runtime.simple_space_serializer",
                "-d",
                str(args.max_depth),
                "-n",
                "1",
                "--random-seed",
                str(case_seed),
                "-o",
                str(source_path),
            ],
            timeout=max(60.0, args.timeout),
            cwd=str(workdir),
        )
        if generated["spawn_error"] or generated["timed_out"] or generated["returncode"] != 0:
            failures += 1
            print(f"FAIL case={index} seed={case_seed} kind=generator-error")
            if generated["stderr"]:
                print(generated["stderr"].rstrip())
            print(f"workdir={workdir}")
            return 1
        if not source_path.is_file():
            failures += 1
            print(f"FAIL case={index} seed={case_seed} kind=generator-error detail=no-output-file")
            print(f"workdir={workdir}")
            return 1
        source = source_path.read_text(errors="replace")
        if args.verbose:
            print(f"case={index} seed={case_seed} bytes={len(source)}")

        target_obj = objects_dir / f"target_{index:04d}.o"
        reference_obj = objects_dir / f"reference_{index:04d}.o"
        target = run_process(
            [binary, "-c", str(source_path), "-o", str(target_obj)],
            timeout=args.timeout,
            cwd=str(source_path.parent),
        )
        combined = target["stdout"] + "\n" + target["stderr"]
        failure_kind = None
        detail = ""
        if target["spawn_error"]:
            failure_kind = "spawn-error"
            detail = target["stderr"].strip()
        elif target["timed_out"]:
            failure_kind = "timeout"
            detail = f"exceeded {args.timeout:g}s"
        elif target["signaled"]:
            failure_kind = "signal"
            try:
                detail = signal.Signals(-target["returncode"]).name
            except ValueError:
                detail = f"signal {-target['returncode']}"
        elif SANITIZER_RE.search(combined):
            failure_kind = "sanitizer"
            match = SANITIZER_RE.search(combined)
            detail = match.group(0) if match else "sanitizer"

        if failure_kind is None:
            reference = run_process(
                [reference_cc, "-std=c99", "-pedantic-errors", "-O0", "-c", str(source_path), "-o", str(reference_obj)],
                timeout=args.timeout,
                cwd=str(source_path.parent),
            )
            reference_combined = reference["stdout"] + "\n" + reference["stderr"]
            if reference["spawn_error"]:
                failure_kind = "reference-error"
                detail = reference["stderr"].strip()
            elif reference["timed_out"]:
                failure_kind = "reference-timeout"
                detail = f"exceeded {args.timeout:g}s"
            elif reference["signaled"]:
                failure_kind = "reference-signal"
                detail = f"signal {-reference['returncode']}"
            elif SANITIZER_RE.search(reference_combined):
                failure_kind = "reference-sanitizer"
                detail = SANITIZER_RE.search(reference_combined).group(0)
            else:
                reference_ok = reference["returncode"] == 0
                target_ok = target["returncode"] == 0
                if target_ok and not target_obj.is_file():
                    failure_kind = "missing-output"
                    detail = "target compiler succeeded without producing an object file"
                elif reference_ok and not target_ok:
                    failure_kind = "rejected-valid-program"
                    detail = first_line(target["stderr"] + "\n" + target["stdout"])
                elif not reference_ok and target_ok:
                    failure_kind = "accepted-invalid-program"
                    detail = first_line(reference["stderr"] + "\n" + reference["stdout"])
                elif not reference_ok and not target_ok:
                    rejected += 1
                    if args.verbose:
                        print(f"case={index} seed={case_seed} result=match-reject")
                else:
                    accepted += 1
                    if args.verbose:
                        print(f"case={index} seed={case_seed} result=match-accept")

        if failure_kind:
            failures += 1
            print(
                f"FAIL case={index} seed={case_seed} kind={failure_kind} "
                f"detail={detail or 'see compiler output'}"
            )
            print(f"source={source_path}")
            reproduce = [
                "python3", "tools/run_fuzz.py", binary, str(grammar_path),
                "--cc", reference_cc, "--seed", str(case_seed), "--iterations", "1",
                "--timeout", f"{args.timeout:g}", "--max-depth", str(args.max_depth),
            ]
            print(f"reproduce={shlex.join(reproduce)}")
            if target["stderr"].strip():
                print("target stderr:")
                print(target["stderr"].rstrip())
            if target["stdout"].strip():
                print("target stdout:")
                print(target["stdout"].rstrip())
            print("source:")
            print(source.rstrip())
            print(f"workdir={workdir}")
            return 1

    print(
        f"qcc fuzz: completed cases={args.iterations} accepted={accepted} "
        f"rejected={rejected} failures={failures} "
        f"workdir={workdir if args.keep else 'removed'}"
    )
    if args.keep:
        print(f"kept workdir: {workdir}")
    else:
        shutil.rmtree(workdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
