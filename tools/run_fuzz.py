#!/usr/bin/env python3
"""Grammar-driven fuzzer for a compiler binary.

Usage: python3 tools/run_fuzz.py <binary> <grammar.g4> [options]

The fuzzer takes only the program under test and an ANTLR grammar as its
inputs. Grammarinator processes the grammar and generates random programs;
the fuzzer runs the binary on each generated program and reports crashes,
hangs, and sanitizer diagnostics. Normal compiler diagnostics are expected
for randomly generated programs and are not failures.
"""

import argparse
import os
import random
import re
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


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Generate random programs from a grammar with Grammarinator and run a binary on them."
    )
    parser.add_argument("binary", help="compiler binary to fuzz")
    parser.add_argument("grammar", help="ANTLR4 .g4 grammar describing the input language")
    parser.add_argument("--seed", type=int, default=env_int("FUZZ_SEED", default_seed()))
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

    workdir = Path(tempfile.mkdtemp(prefix="qcc-fuzz-"))
    grammar_out = workdir / "grammar"
    grammar_out.mkdir()
    cases_dir = workdir / "cases"
    cases_dir.mkdir()
    grammar_name = grammar_path.stem
    generator_name = f"{grammar_name}Generator"

    print(
        f"qcc fuzz: binary={binary} grammar={grammar_path} seed={args.seed} "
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
    diagnosed = 0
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

        result = run_process(
            [binary, str(source_path)],
            timeout=args.timeout,
            cwd=str(source_path.parent),
        )
        combined = result["stdout"] + "\n" + result["stderr"]
        failure_kind = None
        detail = ""
        if result["spawn_error"]:
            failure_kind = "spawn-error"
            detail = result["stderr"].strip()
        elif result["timed_out"]:
            failure_kind = "timeout"
            detail = f"exceeded {args.timeout:g}s"
        elif result["signaled"]:
            failure_kind = "signal"
            try:
                detail = signal.Signals(-result["returncode"]).name
            except ValueError:
                detail = f"signal {-result['returncode']}"
        elif SANITIZER_RE.search(combined):
            failure_kind = "sanitizer"
            match = SANITIZER_RE.search(combined)
            detail = match.group(0) if match else "sanitizer"

        if failure_kind:
            failures += 1
            print(f"FAIL case={index} seed={case_seed} kind={failure_kind} detail={detail}")
            print(f"source={source_path}")
            print(f"reproduce=python3 tools/run_fuzz.py {binary} {grammar_path} --seed {case_seed} --iterations 1 --timeout {args.timeout:g} --max-depth {args.max_depth}")
            if result["stderr"].strip():
                print("stderr:")
                print(result["stderr"].rstrip())
            if result["stdout"].strip():
                print("stdout:")
                print(result["stdout"].rstrip())
            print("source:")
            print(source.rstrip())
            print(f"workdir={workdir}")
            return 1
        if result["returncode"] == 0:
            accepted += 1
        else:
            diagnosed += 1

    print(
        f"qcc fuzz: completed cases={args.iterations} accepted={accepted} "
        f"diagnosed={diagnosed} failures={failures} workdir={workdir if args.keep else 'removed'}"
    )
    if args.keep:
        print(f"kept workdir: {workdir}")
    else:
        shutil.rmtree(workdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
