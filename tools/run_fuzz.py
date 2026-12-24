#!/usr/bin/env python3
"""Csmith-backed fuzzer for a compiler binary.

Usage: python3 tools/run_fuzz.py <binary> [options]

Csmith generates random C programs; the fuzzer compiles each program with the
compiler under test and classifies the result as one of:

  * valid   - the compiler exited 0 and produced an ELF binary
  * error   - the compiler exited nonzero without being killed by a signal
  * crash   - the compiler was terminated by a signal (SIGSEGV, SIGABRT, ...)

Timeouts and compilers that claim success without producing a valid ELF binary
are reported as failures as well. Csmith and its headers are external
dependencies: install them with your package manager (for example
``apt install csmith libcsmith-dev``) or point ``--csmith``/``--include-dir``
(or ``CSMITH``/``CSMITH_INCLUDE``) at an existing installation.
"""

import argparse
import concurrent.futures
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

DEFAULT_ITERATIONS = 256
DEFAULT_TIMEOUT = 10.0
DEFAULT_KEEP=0
BAR_WIDTH = 24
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


def resolve_binary(binary):
    if os.path.sep in binary or (os.path.altsep and os.path.altsep in binary):
        return os.path.abspath(binary)
    found = shutil.which(binary)
    return found or binary


def resolve_csmith(option):
    requested = option or os.environ.get("CSMITH") or "csmith"
    if os.path.sep in requested or (os.path.altsep and os.path.altsep in requested):
        candidate = os.path.abspath(requested)
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
        return None
    found = shutil.which(requested)
    if found and os.access(found, os.X_OK):
        return found
    return None


def find_include_dir(explicit, csmith_binary):
    candidates = []
    explicit_requested = explicit is not None
    if explicit:
        candidates.append(Path(explicit))
    env_include = os.environ.get("CSMITH_INCLUDE")
    if env_include:
        explicit_requested = True
        candidates.append(Path(env_include))
    if not explicit_requested and csmith_binary:
        prefix = Path(csmith_binary).resolve().parent.parent
        candidates.append(prefix / "include" / "csmith")
        candidates.append(prefix / "include")
    if not explicit_requested:
        candidates.extend([
            Path("/usr/include/csmith"),
            Path("/usr/local/include/csmith"),
            Path("/usr/include"),
            Path("/usr/local/include"),
        ])
    seen = set()
    for candidate in candidates:
        key = str(candidate)
        if key in seen:
            continue
        seen.add(key)
        if (candidate / "csmith.h").is_file():
            return str(candidate.resolve())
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
        return {
            "returncode": None,
            "stdout": "",
            "stderr": str(exc),
            "timed_out": False,
            "signaled": False,
            "spawn_error": True,
        }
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


def signal_name(returncode):
    number = -returncode
    try:
        return signal.Signals(number).name
    except ValueError:
        return f"signal {number}"


def is_valid_binary(path):
    try:
        if not path.is_file() or path.stat().st_size < 4:
            return False
        with path.open("rb") as handle:
            return handle.read(4) == b"\x7fELF"
    except OSError:
        return False


def first_line(text):
    for line in text.splitlines():
        line = line.strip()
        if line:
            return line[:300]
    return ""


class ProgressBar:
    def __init__(self, total, stream=None, width=BAR_WIDTH):
        self.total = total
        self.stream = stream or sys.stderr
        self.width = width
        self.dirty = False
        self.width_used = 0

    def update(self, done, valid, errors, crashes, timeouts, invalid):
        ratio = done / self.total if self.total else 1.0
        filled = int(round(self.width * ratio))
        bar = "#" * filled + "-" * (self.width - filled)
        percent = int(100 * ratio)
        line = (
            f"\r[{bar}] {percent:3d}% {done}/{self.total} | "
            f"valid={valid} errors={errors} crashes={crashes} "
            f"timeouts={timeouts} invalid={invalid}"
        )
        padding = max(0, self.width_used - len(line))
        self.stream.write(line + " " * padding)
        self.stream.flush()
        self.width_used = len(line)
        self.dirty = True

    def close(self):
        if self.dirty:
            self.stream.write("\n")
            self.stream.flush()
            self.dirty = False


def default_jobs():
    return max(1, (os.cpu_count() or 8) // 2)


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Generate random C programs with Csmith and run a compiler on them."
    )
    parser.add_argument("binary", help="compiler binary to fuzz")
    parser.add_argument(
        "--csmith",
        default=None,
        help="csmith executable (default: $CSMITH or csmith on PATH)",
    )
    parser.add_argument(
        "--include-dir",
        default=None,
        help="directory containing csmith.h (default: $CSMITH_INCLUDE or detected)",
    )
    parser.add_argument(
        "--seed",
        type=int,
        default=env_int("FUZZ_SEED", default_seed()),
        help="base Csmith seed (default: $FUZZ_SEED or random)",
    )
    parser.add_argument(
        "--iterations",
        type=int,
        default=env_int("FUZZ_ITERATIONS", DEFAULT_ITERATIONS),
        help=f"number of generated programs (default: {DEFAULT_ITERATIONS})",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=env_float("FUZZ_TIMEOUT", DEFAULT_TIMEOUT),
        help=f"seconds allowed per compiler run (default: {DEFAULT_TIMEOUT:g})",
    )
    parser.add_argument(
        "--jobs",
        type=int,
        default=env_int("FUZZ_JOBS", default_jobs()),
        help="parallel case workers (default: half of available CPUs, or $FUZZ_JOBS)",
    )
    parser.add_argument(
        "--keep",
        action="store_true",
        default=env_int("FUZZ_KEEP", DEFAULT_KEEP),
        help="keep the temporary work directory and generated cases",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="print each generated case and its result",
    )
    return parser.parse_args(argv)


def format_failure(index, case_seed, kind, detail, source_path, reproduce, result=None, workdir=None):
    lines = [f"FAIL case={index} seed={case_seed} kind={kind} detail={detail}"]
    if kind == "crash" and result is not None and result.get("returncode") is not None:
        if result["returncode"] < 0 and detail == "signal":
            lines[0] = f"FAIL case={index} seed={case_seed} kind=crash signal={signal_name(result['returncode'])}"
        lines.append(f"signal={signal_name(result['returncode'])}")
    lines.append(f"source={source_path}")
    lines.append(f"reproduce={shlex.join(reproduce)}")
    if result is not None:
        if result.get("stderr", "").strip():
            lines.append("target stderr:")
            lines.append(result["stderr"].rstrip())
        if result.get("stdout", "").strip():
            lines.append("target stdout:")
            lines.append(result["stdout"].rstrip())
    if workdir is not None:
        lines.append(f"workdir={workdir}")
    return "\n".join(lines)


def write_output_logs(case_dir, result, prefix=""):
    """Persist captured stdout/stderr for a case run inside its case directory."""
    (case_dir / f"{prefix}stdout.log").write_text(
        result.get("stdout", ""), encoding="utf-8", errors="replace"
    )
    (case_dir / f"{prefix}stderr.log").write_text(
        result.get("stderr", ""), encoding="utf-8", errors="replace"
    )


def run_case(index, case_seed, cases_dir, binary, csmith, include_dir, args, workdir):
    counts = {
        "valid": 0,
        "errors": 0,
        "crashes": 0,
        "timeouts": 0,
        "invalid": 0,
        "failures": 0,
    }
    verbose_lines = []
    failure = None
    case_dir = cases_dir / f"case_{index:04d}"
    case_dir.mkdir(parents=True, exist_ok=True)
    source_path = case_dir / "source.c"
    binary_path = case_dir / "program"
    reproduce = [
        "python3",
        "tools/run_fuzz.py",
        binary,
        "--seed",
        str(case_seed),
        "--iterations",
        "1",
        "--timeout",
        f"{args.timeout:g}",
        "--csmith",
        csmith,
        "--include-dir",
        include_dir,
    ]
    generated = run_process(
        [csmith, "--seed", str(case_seed), "--output", str(source_path)],
        timeout=max(30.0, args.timeout),
        cwd=str(case_dir),
    )
    write_output_logs(case_dir, generated, prefix="generator_")
    if (
        generated["spawn_error"]
        or generated["timed_out"]
        or generated["returncode"] != 0
        or not source_path.is_file()
    ):
        if generated["spawn_error"]:
            detail = "spawn-error"
        elif generated["timed_out"]:
            detail = "timeout"
        elif generated["returncode"] != 0:
            detail = f"exit={generated['returncode']}"
        else:
            detail = "missing-source"
        counts["failures"] += 1
        failure = format_failure(
            index,
            case_seed,
            "generator-error",
            detail,
            source_path,
            reproduce,
            generated,
            workdir,
        )
        return {"counts": counts, "verbose": verbose_lines, "failure": failure}

    if args.verbose:
        verbose_lines.append(
            f"case={index} seed={case_seed} generated bytes={source_path.stat().st_size}"
        )

    target = run_process(
        [binary, "-I", include_dir, str(source_path), "-o", str(binary_path)],
        timeout=args.timeout,
        cwd=str(case_dir),
    )
    write_output_logs(case_dir, target)
    combined = (target["stdout"] + "\n" + target["stderr"]).strip()

    if target["timed_out"]:
        counts["timeouts"] += 1
        counts["failures"] += 1
        failure = format_failure(
            index,
            case_seed,
            "timeout",
            f"timeout-after-{args.timeout:g}s",
            source_path,
            reproduce,
            target,
            workdir,
        )
        if args.verbose:
            verbose_lines.append(f"case={index} seed={case_seed} result=timeout")
    elif target["spawn_error"]:
        counts["failures"] += 1
        detail = target["stderr"].strip() or "spawn failed"
        failure = format_failure(
            index,
            case_seed,
            "spawn-error",
            detail,
            source_path,
            reproduce,
            target,
            workdir,
        )
    elif target["signaled"]:
        counts["crashes"] += 1
        counts["failures"] += 1
        failure = format_failure(
            index,
            case_seed,
            "crash",
            "signal",
            source_path,
            reproduce,
            target,
            workdir,
        )
        if args.verbose:
            verbose_lines.append(
                f"case={index} seed={case_seed} result=crash signal={signal_name(target['returncode'])}"
            )
    elif SANITIZER_RE.search(combined):
        counts["crashes"] += 1
        counts["failures"] += 1
        match = SANITIZER_RE.search(combined)
        failure = format_failure(
            index,
            case_seed,
            "crash",
            f"sanitizer:{match.group(0)}",
            source_path,
            reproduce,
            target,
            workdir,
        )
        if args.verbose:
            verbose_lines.append(f"case={index} seed={case_seed} result=crash detail=sanitizer")
    elif target["returncode"] != 0:
        counts["errors"] += 1
        if args.verbose:
            verbose_lines.append(
                f"case={index} seed={case_seed} result=error exit={target['returncode']}"
            )
    elif not binary_path.is_file():
        counts["invalid"] += 1
        counts["failures"] += 1
        failure = format_failure(
            index,
            case_seed,
            "invalid-binary",
            "missing-output",
            source_path,
            reproduce,
            target,
            workdir,
        )
        if args.verbose:
            verbose_lines.append(f"case={index} seed={case_seed} result=invalid detail=missing-output")
    elif not is_valid_binary(binary_path):
        counts["invalid"] += 1
        counts["failures"] += 1
        failure = format_failure(
            index,
            case_seed,
            "invalid-binary",
            "not-elf",
            source_path,
            reproduce,
            target,
            workdir,
        )
        if args.verbose:
            verbose_lines.append(f"case={index} seed={case_seed} result=invalid detail=not-elf")
    else:
        counts["valid"] += 1
        if args.verbose:
            verbose_lines.append(f"case={index} seed={case_seed} result=valid")
    return {"counts": counts, "verbose": verbose_lines, "failure": failure}


def main(argv=None):
    args = parse_args(argv)
    if args.iterations < 1:
        print("qcc fuzz: --iterations must be at least 1", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("qcc fuzz: --timeout must be positive", file=sys.stderr)
        return 2
    if args.jobs < 1:
        print("qcc fuzz: --jobs must be at least 1", file=sys.stderr)
        return 2

    binary = resolve_binary(args.binary)
    if not os.path.isfile(binary):
        print(f"qcc fuzz: binary not found: {args.binary}", file=sys.stderr)
        return 2

    csmith = resolve_csmith(args.csmith)
    if not csmith:
        requested = args.csmith or os.environ.get("CSMITH") or "csmith"
        print(
            f"qcc fuzz: csmith not found: {requested}; install csmith and its headers "
            "(for example: apt install csmith libcsmith-dev) or set CSMITH/CSMITH_INCLUDE",
            file=sys.stderr,
        )
        return 2

    include_dir = find_include_dir(args.include_dir, csmith)
    if not include_dir:
        print(
            "qcc fuzz: csmith headers not found (csmith.h); install libcsmith-dev "
            "or pass --include-dir/CSMITH_INCLUDE",
            file=sys.stderr,
        )
        return 2

    workdir = Path(tempfile.mkdtemp(prefix="qcc-fuzz-"))
    cases_dir = workdir / "cases"
    cases_dir.mkdir()
    print(
        f"qcc fuzz: binary={binary} csmith={csmith} include={include_dir} "
        f"seed={args.seed} iterations={args.iterations} timeout={args.timeout:g} "
        f"jobs={args.jobs}",
        flush=True,
    )

    totals = {
        "valid": 0,
        "errors": 0,
        "crashes": 0,
        "timeouts": 0,
        "invalid": 0,
        "failures": 0,
    }
    verbose_by_index = {}
    failure_reports = []
    progress = ProgressBar(args.iterations)
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            futures = {
                pool.submit(
                    run_case,
                    index,
                    args.seed + index,
                    cases_dir,
                    binary,
                    csmith,
                    include_dir,
                    args,
                    workdir,
                ): index
                for index in range(args.iterations)
            }
            done = 0
            for future in concurrent.futures.as_completed(futures):
                index = futures[future]
                result = future.result()
                for key, value in result["counts"].items():
                    totals[key] += value
                done += 1
                progress.update(
                    done,
                    totals["valid"],
                    totals["errors"],
                    totals["crashes"],
                    totals["timeouts"],
                    totals["invalid"],
                )
                if result["verbose"]:
                    verbose_by_index[index] = result["verbose"]
                if result["failure"] is not None:
                    failure_reports.append((index, result["failure"]))
    finally:
        progress.close()

    for index in sorted(verbose_by_index):
        for line in verbose_by_index[index]:
            print(line)
    failure_reports.sort(key=lambda item: item[0])
    for _index, report in failure_reports:
        print(report)

    keep_workdir = bool(failure_reports) or args.keep
    status = str(workdir) if keep_workdir else "removed"
    print(
        f"qcc fuzz: completed cases={args.iterations} valid={totals['valid']} "
        f"errors={totals['errors']} crashes={totals['crashes']} "
        f"timeouts={totals['timeouts']} invalid={totals['invalid']} "
        f"failures={totals['failures']} workdir={status}"
    )
    if args.keep:
        print(f"kept workdir: {workdir}")
    if not keep_workdir:
        shutil.rmtree(workdir, ignore_errors=True)
    return 1 if totals["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
