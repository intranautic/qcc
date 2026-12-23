#!/usr/bin/env python3
"""Run qcc's deterministic grammar-driven parser fuzz suite.

Valid generated programs are differential-tested against GCC.  Malformed
programs must be rejected cleanly, while generally mutated inputs must be
handled gracefully (clean accept or clean reject).
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field, replace
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

from fuzz_generator import CATEGORIES, ProgramGenerator
from fuzz_mutations import content_hash, general_mutation
from fuzz_minimize import minimize_source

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
    branch: str = ""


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


class WorkerCancellation:
    """Thread-safe cancellation token tracking active child process groups."""

    def __init__(self):
        self._event = threading.Event()
        self._lock = threading.Lock()
        self._active = set()

    @property
    def cancelled(self):
        return self._event.is_set()

    def is_cancelled(self):
        return self._event.is_set()

    def register(self, proc):
        with self._lock:
            if self._event.is_set():
                self._kill(proc)
                return False
            self._active.add(proc)
            return True

    def unregister(self, proc):
        with self._lock:
            self._active.discard(proc)

    def cancel(self):
        self._event.set()
        with self._lock:
            procs = list(self._active)
        for proc in procs:
            self._kill(proc)

    def active_count(self):
        with self._lock:
            return len(self._active)

    @staticmethod
    def _kill(proc):
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass


def _cancel_requested(cancel):
    if cancel is None:
        return False
    if hasattr(cancel, "is_cancelled"):
        return bool(cancel.is_cancelled())
    if hasattr(cancel, "is_set"):
        return bool(cancel.is_set())
    if callable(cancel):
        return bool(cancel())
    return bool(cancel)


def _collapse(text):
    return re.sub(r"\s+", " ", text.strip())


def _normalize_detail_locations(text):
    text = re.sub(
        r"(?:[A-Za-z]:)?(?:[^\s:()]+/)*[^\s:()]+:\d+(?::\d+)?",
        "<loc>", text)
    return re.sub(r"\b0x[0-9a-fA-F]+\b", "0xADDR", text)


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
        cleaned = _normalize_detail_locations(cleaned)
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
            detail = _collapse(_normalize_detail_locations(
                line[index + len("error:"):]))
            if detail:
                return detail
    for line in lines:
        if SANITIZER_MARK.search(line):
            return _sanitizer_detail(stderr)
    for line in lines:
        if line.strip():
            return _collapse(_normalize_detail_locations(line))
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
    if _cancel_requested(cancel):
        return RunResult(None, "", "", False, False, "cancelled")
    proc = subprocess.Popen(
        cmd,
        cwd=cwd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    registered = False
    if cancel is not None and hasattr(cancel, "register"):
        if not cancel.register(proc):
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
            try:
                proc.communicate(timeout=1.0)
            except subprocess.TimeoutExpired:
                pass
            return RunResult(None, "", "", False, False, "cancelled")
        registered = True

    def _kill_and_drain():
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
        try:
            return proc.communicate(timeout=1.0)
        except subprocess.TimeoutExpired:
            try:
                proc.kill()
            except OSError:
                pass
            try:
                return proc.communicate(timeout=1.0)
            except subprocess.TimeoutExpired:
                return "", ""

    try:
        if cancel is None:
            try:
                stdout, stderr = proc.communicate(timeout=timeout)
            except subprocess.TimeoutExpired:
                stdout, stderr = _kill_and_drain()
                return RunResult(None, stdout, stderr, True, False, phase)
            return RunResult(proc.returncode, stdout, stderr, False,
                             proc.returncode < 0, phase)

        deadline = time.monotonic() + timeout
        while True:
            if _cancel_requested(cancel):
                stdout, stderr = _kill_and_drain()
                return RunResult(None, stdout, stderr, False, False,
                                 "cancelled")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                stdout, stderr = _kill_and_drain()
                return RunResult(None, stdout, stderr, True, False, phase)
            try:
                stdout, stderr = proc.communicate(
                    timeout=min(0.05, remaining))
                return RunResult(proc.returncode, stdout, stderr, False,
                                 proc.returncode < 0, phase)
            except subprocess.TimeoutExpired:
                continue
    finally:
        if registered:
            cancel.unregister(proc)


def _signal_name(returncode):
    number = -returncode if returncode is not None and returncode < 0 else 0
    try:
        return signal.Signals(number).name
    except ValueError:
        return "signal-%d" % number


def _failure_branch(result):
    if result.timed_out:
        return "timeout"
    if result.signaled:
        return "signaled"
    if result.returncode is None:
        if result.phase == "cancelled":
            return "cancelled"
        return "unknown"
    return "accepted" if result.returncode == 0 else "rejected"


def _with_branch(failure, result):
    if failure is None:
        return None
    return replace(failure, branch=_failure_branch(result))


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


def run_valid_case(case, workdir, qcc, cc, timeout, env=None, cancel=None):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    gbin = os.path.join(case_dir, "gcc-bin")
    qbin = os.path.join(case_dir, "qcc-bin")

    gcc_compile = _run(
        [cc, "-std=c99", "-O0", source, "-o", gbin],
        timeout, cwd=case_dir, env=env, phase="gcc-compile", cancel=cancel)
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
        phase="qcc-compile", cancel=cancel)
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
        [gbin], timeout, cwd=case_dir, env=env, phase="gcc-run",
        cancel=cancel)
    failure = _process_failure(
        case, gcc_run, "reference GCC execution: %s", "gcc-reject",
        "gcc-reject")
    if failure:
        return _outcome_fail(case, failure, case_dir)
    failure = _check_sanitizer(case, "GCC execution", gcc_run)
    if failure:
        return _outcome_fail(case, failure, case_dir)

    qcc_run = _run(
        [qbin], timeout, cwd=case_dir, env=env, phase="qcc-run",
        cancel=cancel)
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


def run_invalid_case(case, workdir, qcc, timeout, env=None, cancel=None,
                     cc="gcc"):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    reference = _run(
        [cc, "-std=c99", "-fsyntax-only", source], timeout, cwd=case_dir,
        env=env, phase="reference-syntax", cancel=cancel)
    if reference.timed_out:
        failure = make_failure(
            case.kind, "invalid-reference-accepted", "reference-timeout",
            "reference compiler timed out checking malformed input")
        return _outcome_fail(case, failure, case_dir)
    if reference.signaled:
        failure = make_failure(
            case.kind, "invalid-reference-accepted",
            "reference-signal:%s" % _signal_name(reference.returncode),
            "reference compiler terminated while checking malformed input")
        return _outcome_fail(case, failure, case_dir)
    if reference.returncode == 0:
        failure = make_failure(
            case.kind, "invalid-reference-accepted", "reference-accepted",
            "reference compiler accepted malformed input")
        return _outcome_fail(case, failure, case_dir)
    proc = _run(
        [qcc, "-fsyntax-only", source], timeout, cwd=case_dir, env=env,
        phase="qcc-syntax", cancel=cancel)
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


def run_mutated_case(case, workdir, qcc, timeout, env=None, cancel=None):
    case_dir = _new_case_dir(workdir, case)
    source = _write_case(case_dir, case.source)
    proc = _run(
        [qcc, "-fsyntax-only", source], timeout, cwd=case_dir, env=env,
        phase="qcc-syntax", cancel=cancel)
    failure = _process_failure(
        case, proc, "qcc mutated input handling: %s")
    if failure:
        return _outcome_fail(case, _with_branch(failure, proc), case_dir)
    failure = _check_sanitizer(case, "qcc mutated input handling", proc)
    if failure:
        return _outcome_fail(case, _with_branch(failure, proc), case_dir)
    leftovers = _leftovers(case_dir)
    if leftovers:
        failure = make_failure(
            case.kind, "leftover-files", leftovers[0],
            "mutated input handling left output files: %s" %
            ", ".join(leftovers))
        return _outcome_fail(case, _with_branch(failure, proc), case_dir)
    if proc.stdout:
        failure = make_failure(
            case.kind, "diagnostic-missing", "unexpected-stdout",
            "mutated input handling wrote to stdout:\n%s" % proc.stdout)
        return _outcome_fail(case, _with_branch(failure, proc), case_dir)
    if proc.returncode == 0:
        return _outcome_pass(case, case_dir)
    if "error:" not in proc.stderr:
        detail = normalize_error_detail(proc.stderr) or "no-error-diagnostic"
        failure = make_failure(
            case.kind, "diagnostic-missing", detail,
            "qcc rejected mutated input without a diagnostic:\n%s%s" %
            (proc.stdout, proc.stderr))
        return _outcome_fail(case, _with_branch(failure, proc), case_dir)
    return _outcome_pass(case, case_dir)


@dataclass(frozen=True)
class MutationBase:
    source: str
    origin: str
    category: str
    base_hash: str
    tags: tuple = ()


@dataclass(frozen=True)
class CorpusEntry:
    content_hash: str
    source: str
    category: str = ""
    tags: tuple = ()
    filename: str = ""

    @property
    def hash(self):
        return self.content_hash


@dataclass(frozen=True)
class CorpusSnapshot:
    entries: tuple = ()

    @property
    def hashes(self):
        return tuple((entry.filename, entry.content_hash)
                     for entry in self.entries)


class CorpusMismatchError(Exception):
    """Raised when the current corpus differs from a recorded snapshot."""


def _snapshot_manifest(snapshot):
    snapshot = _normalize_snapshot(snapshot)
    return [
        {
            "file": entry.filename,
            "hash": entry.content_hash,
            "category": entry.category,
            "tags": list(entry.tags),
        }
        for entry in snapshot.entries
    ]


def _normalize_snapshot(value):
    if isinstance(value, CorpusSnapshot):
        return value
    entries = []
    if isinstance(value, dict):
        value = value.get("entries", value.get("corpus", []))
    for item in value or ():
        if isinstance(item, CorpusEntry):
            entries.append(item)
            continue
        entries.append(CorpusEntry(
            content_hash=item.get("hash", item.get("content_hash", "")),
            source=item.get("source", ""),
            category=item.get("category", ""),
            tags=tuple(item.get("tags", ()) or ()),
            filename=item.get("file", item.get("name", "")),
        ))
    return CorpusSnapshot(tuple(entries))


def verify_corpus_snapshot(expected, current):
    expected = _normalize_snapshot(expected)
    current = _normalize_snapshot(current)
    if expected.hashes != current.hashes:
        raise CorpusMismatchError(
            "corpus snapshot mismatch: recorded=%s current=%s" %
            (list(expected.hashes), list(current.hashes)))


def _atomic_write_bytes(path, data, overwrite=False):
    directory = os.path.dirname(os.path.abspath(path)) or "."
    if not overwrite and os.path.exists(path):
        return False
    fd, temporary = tempfile.mkstemp(prefix=".qcc-fuzz-", dir=directory)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        if overwrite:
            os.replace(temporary, path)
            return True
        try:
            os.link(temporary, path)
        except FileExistsError:
            return False
        return True
    finally:
        try:
            os.unlink(temporary)
        except FileNotFoundError:
            pass


def _json_bytes(payload):
    return (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode(
        "utf-8")


def load_corpus(directory):
    entries = []
    if not directory or not os.path.isdir(directory):
        return CorpusSnapshot(())
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".c"):
            continue
        path = os.path.join(directory, name)
        if not os.path.isfile(path) or os.path.islink(path):
            continue
        with open(path, "rb") as handle:
            raw = handle.read()
        digest = content_hash(raw)
        try:
            source = raw.decode("utf-8")
        except UnicodeDecodeError:
            continue
        category = ""
        tags = ()
        metadata_path = os.path.join(directory, name[:-2] + ".json")
        if os.path.isfile(metadata_path):
            try:
                with open(metadata_path, encoding="utf-8") as handle:
                    metadata = json.load(handle)
                if isinstance(metadata, dict):
                    category = metadata.get("category", "") or ""
                    tags = tuple(metadata.get("tags", ()) or ())
            except (OSError, ValueError):
                category = ""
                tags = ()
        entries.append(CorpusEntry(
            content_hash=digest,
            source=source,
            category=category,
            tags=tags,
            filename=name,
        ))
    entries.sort(key=lambda entry: (entry.filename, entry.content_hash))
    return CorpusSnapshot(tuple(entries))


def commit_corpus(directory, passing_valid_cases):
    added = []
    if not directory:
        return added
    os.makedirs(directory, exist_ok=True)
    for case in passing_valid_cases:
        if getattr(case, "kind", "valid") not in ("valid", ""):
            continue
        source = case.source
        digest = content_hash(source)
        name = digest + ".c"
        path = os.path.join(directory, name)
        existed = os.path.exists(path)
        if not existed:
            wrote = _atomic_write_bytes(
                path, source.encode("utf-8"), overwrite=False)
            if wrote:
                added.append(CorpusEntry(
                    content_hash=digest,
                    source=source,
                    category=getattr(case, "category", "") or "",
                    tags=tuple(getattr(case, "tags", ()) or ()),
                    filename=name,
                ))
        metadata_path = os.path.join(directory, digest + ".json")
        if not os.path.exists(metadata_path):
            metadata = {
                "hash": digest,
                "category": getattr(case, "category", "") or "",
                "tags": list(getattr(case, "tags", ()) or ()),
            }
            _atomic_write_bytes(
                metadata_path, _json_bytes(metadata), overwrite=False)
    return added


class SeedScheduler:
    """Deterministic mutation-base selection seam."""

    def mutation_bases(self, iteration, generated, corpus, count):
        if count <= 0:
            return []
        generated_tags = tuple(getattr(generated, "tags", ()) or ())
        generated_category = getattr(generated, "category", "") or ""
        pool = [MutationBase(
            source=generated.source,
            origin="generated",
            category=generated_category,
            base_hash=content_hash(generated.source),
            tags=generated_tags,
        )]
        snapshot = _normalize_snapshot(corpus)
        corpus_entries = sorted(
            snapshot.entries, key=lambda entry: (entry.filename,
                                                 entry.content_hash))
        for entry in corpus_entries:
            pool.append(MutationBase(
                source=entry.source,
                origin=entry.filename or entry.content_hash,
                category=entry.category or generated_category,
                base_hash=entry.content_hash or content_hash(entry.source),
                tags=tuple(entry.tags),
            ))
        selected = []
        for mutation_index in range(count):
            selected.append(pool[(iteration + mutation_index) % len(pool)])
        return selected


def build_cases(generator, seed, iterations, categories, mutations, scheduler,
                corpus, replay_index=None):
    if categories is None:
        categories = list(CATEGORIES)
    elif isinstance(categories, str):
        categories = [name for name in categories.split(",") if name]
    else:
        categories = list(categories)
    if not categories:
        categories = list(CATEGORIES)
    indices = [replay_index] if replay_index is not None else list(
        range(iterations))
    cases = []
    case_index = 0
    snapshot = _normalize_snapshot(corpus)
    for index in indices:
        category = categories[index % len(categories)]
        valid = generator.valid_case(index, category)
        invalid = generator.invalid_case(index, valid.source)
        cases.append(FuzzInput(
            source=valid.source,
            category=valid.category,
            kind="valid",
            iteration=index,
            case_index=case_index,
            tags=tuple(valid.tags),
            operator=valid.operator,
            origin="generated",
        ))
        case_index += 1
        cases.append(FuzzInput(
            source=invalid.source,
            category=invalid.category,
            kind="invalid",
            iteration=index,
            case_index=case_index,
            tags=tuple(invalid.tags),
            operator=invalid.operator,
            origin="generated",
        ))
        case_index += 1
        bases = scheduler.mutation_bases(index, valid, snapshot, mutations)
        for mutation_index, base in enumerate(bases):
            mutation = general_mutation(
                base.source, seed, index, ordinal=mutation_index)
            metadata = {
                "base_source": base.source,
                "origin": base.origin,
                "base_hash": base.base_hash,
                "operator": mutation.operator,
                "description": mutation.description,
            }
            cases.append(FuzzInput(
                source=mutation.source,
                category=base.category,
                kind="mutated",
                iteration=index,
                case_index=case_index,
                mutation_index=mutation_index,
                origin=base.origin,
                base_hash=base.base_hash,
                operator=mutation.operator,
                description=mutation.description,
                tags=tuple(base.tags),
                metadata=metadata,
            ))
            case_index += 1
    return cases


def _run_oracle(case, workdir, qcc, cc, timeout, env=None, cancel=None):
    if case.kind == "valid":
        return run_valid_case(case, workdir, qcc, cc, timeout, env,
                              cancel=cancel)
    if case.kind == "invalid":
        return run_invalid_case(case, workdir, qcc, timeout, env,
                                cancel=cancel, cc=cc)
    return run_mutated_case(case, workdir, qcc, timeout, env,
                            cancel=cancel)


def _execute_case_worker(case, workdir, qcc, cc, timeout, env, cancel):
    if cancel is not None and cancel.is_cancelled():
        return None
    return _run_oracle(case, workdir, qcc, cc, timeout, env,
                       cancel=cancel)


def make_minimize_predicate(input_case, qcc, cc, timeout, env,
                            original_failure):
    original_signature = original_failure.signature
    kind = input_case.kind
    cache = {}

    def predicate(candidate):
        if candidate in cache:
            return cache[candidate]
        workdir = tempfile.mkdtemp(prefix="qcc-fuzz-min-")
        try:
            trial = FuzzInput(
                source=candidate,
                category=input_case.category,
                kind=input_case.kind,
                iteration=input_case.iteration,
                case_index=input_case.case_index,
                mutation_index=input_case.mutation_index,
                origin=input_case.origin,
                base_hash=input_case.base_hash,
                operator=input_case.operator,
                description=input_case.description,
                tags=tuple(input_case.tags),
                metadata=dict(input_case.metadata),
            )
            if kind == "invalid":
                path = os.path.join(workdir, "candidate.c")
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write(candidate)
                reference = _run(
                    [cc, "-std=c99", "-fsyntax-only", path], timeout,
                    cwd=workdir, env=env, phase="gcc-syntax")
                if reference.timed_out or reference.signaled or \
                        reference.returncode == 0:
                    cache[candidate] = False
                    return False
                outcome = run_invalid_case(
                    trial, workdir, qcc, timeout, env, cc=cc)
                result = (
                    not outcome.passed and outcome.failure is not None and
                    outcome.failure.signature == original_signature)
                cache[candidate] = result
                return result
            if kind == "valid":
                outcome = run_valid_case(
                    trial, workdir, qcc, cc, timeout, env)
                if outcome.passed or outcome.failure is None:
                    cache[candidate] = False
                    return False
                if outcome.failure.failure_class == "gcc-reject":
                    cache[candidate] = False
                    return False
                result = outcome.failure.signature == original_signature
                cache[candidate] = result
                return result
            outcome = run_mutated_case(trial, workdir, qcc, timeout, env)
            if outcome.passed or outcome.failure is None:
                cache[candidate] = False
                return False
            if original_failure.branch and \
                    outcome.failure.branch != original_failure.branch:
                cache[candidate] = False
                return False
            result = outcome.failure.signature == original_signature
            cache[candidate] = result
            return result
        finally:
            shutil.rmtree(workdir, ignore_errors=True)

    return predicate


def _options_dict(options):
    if isinstance(options, argparse.Namespace):
        return dict(vars(options))
    if isinstance(options, dict):
        return dict(options)
    if options is None:
        return {}
    return dict(vars(options))


def _reproduce_command(options, input_case):
    options = _options_dict(options)
    seed = options.get("seed", DEFAULT_SEED)
    iterations = options.get("iterations", DEFAULT_ITERATIONS)
    iteration = input_case.iteration
    if not isinstance(iterations, int) or iterations <= iteration:
        iterations = iteration + 1
    parts = [
        "python3", "tools/run_fuzz.py",
        "--seed", str(seed),
        "--iterations", str(iterations),
        "--replay", str(iteration),
    ]
    qcc = options.get("qcc")
    cc = options.get("cc")
    if qcc:
        parts.extend(["--qcc", str(qcc)])
    if cc:
        parts.extend(["--cc", str(cc)])
    timeout = options.get("timeout")
    if timeout is not None:
        parts.extend(["--timeout", str(timeout)])
    mutations = options.get("mutations")
    if mutations is not None:
        parts.extend(["--mutations", str(mutations)])
    if options.get("category"):
        parts.extend(["--category", str(options.get("category"))])
    if options.get("corpus"):
        parts.extend(["--corpus", str(options.get("corpus"))])
    if options.get("artifacts"):
        parts.extend(["--artifacts", str(options.get("artifacts"))])
    env_values = options.get("env") or ()
    if isinstance(env_values, str):
        env_values = [env_values]
    for value in env_values:
        if value:
            parts.extend(["--env", str(value)])
    if options.get("no_minimize"):
        parts.append("--no-minimize")
    return shlex.join(parts)


def _minimized_dict(result):
    if result is None:
        return None
    if isinstance(result, dict):
        return result
    return {
        "improved": bool(getattr(result, "improved", False)),
        "evaluations": int(getattr(result, "evaluations", 0)),
        "elapsed": float(getattr(result, "elapsed", 0.0)),
        "budget_exhausted": bool(
            getattr(result, "budget_exhausted", False)),
        "source": getattr(result, "source", ""),
    }


def write_artifact(artifact_root, input_case, failure, snapshot, options,
                   minimized=None):
    os.makedirs(artifact_root, exist_ok=True)
    stem = re.sub(r"[^A-Za-z0-9._-]+", "_", failure.signature)
    stem = stem.strip("._-")[:100] or "failure"
    stem = "%s-%s" % (stem, content_hash(failure.signature)[:12])
    target = None
    suffix = 1
    while target is None:
        candidate = (os.path.join(artifact_root, stem) if suffix == 1
                     else os.path.join(artifact_root,
                                       "%s-%d" % (stem, suffix)))
        if os.path.exists(candidate):
            suffix += 1
            continue
        try:
            os.makedirs(candidate)
        except FileExistsError:
            suffix += 1
            continue
        target = candidate
    with open(os.path.join(target, "case.c"), "w", encoding="utf-8") as handle:
        handle.write(input_case.source)
    options = _options_dict(options)
    metadata = {
        "input": {
            "kind": input_case.kind,
            "category": input_case.category,
            "iteration": input_case.iteration,
            "case_index": input_case.case_index,
            "mutation_index": input_case.mutation_index,
            "origin": input_case.origin,
            "base_hash": input_case.base_hash,
            "operator": input_case.operator,
            "description": input_case.description,
            "tags": list(input_case.tags),
            "metadata": dict(input_case.metadata),
        },
        "failure": {
            "kind": failure.kind,
            "failure_class": failure.failure_class,
            "detail": failure.detail,
            "signature": failure.signature,
            "message": failure.message,
        },
        "corpus": _snapshot_manifest(snapshot),
        "options": options,
        "reproduce": _reproduce_command(options, input_case),
    }
    if "base_source" in input_case.metadata:
        metadata["base_source"] = input_case.metadata["base_source"]
        metadata["base_hash"] = input_case.base_hash
        metadata["origin"] = input_case.origin
        metadata["operator"] = input_case.operator
    minimized_data = _minimized_dict(minimized)
    if minimized_data is not None:
        metadata["minimized"] = minimized_data
        min_source = minimized_data.get("source", input_case.source)
        with open(os.path.join(target, "case.min.c"), "w",
                  encoding="utf-8") as handle:
            handle.write(min_source)
        min_meta = {
            "source_file": "case.min.c",
            "minimized": minimized_data,
        }
        _atomic_write_bytes(
            os.path.join(target, "minimized.json"), _json_bytes(min_meta),
            overwrite=False)
    _atomic_write_bytes(
        os.path.join(target, "metadata.json"), _json_bytes(metadata),
        overwrite=False)
    return target


def write_campaign_manifest(artifact_root, seed, options, snapshot):
    os.makedirs(artifact_root, exist_ok=True)
    path = os.path.join(artifact_root, "campaign.json")
    if os.path.exists(path):
        return path
    manifest = {
        "seed": seed,
        "options": _options_dict(options),
        "corpus": _snapshot_manifest(snapshot),
    }
    _atomic_write_bytes(path, _json_bytes(manifest), overwrite=False)
    return path


def load_campaign_manifest(artifact_root):
    path = os.path.join(artifact_root, "campaign.json")
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def _unique_minimized_path(directory, source_name):
    if source_name.endswith(".c"):
        stem = source_name[:-2]
    else:
        stem = source_name
    candidate = os.path.join(directory, stem + ".min.c")
    suffix = 1
    while os.path.exists(candidate):
        candidate = os.path.join(directory, "%s.min.%d.c" % (stem, suffix))
        suffix += 1
    return candidate


def _unique_metadata_path(directory, base_name):
    candidate = os.path.join(directory, base_name)
    if not os.path.exists(candidate):
        return candidate
    stem = base_name[:-5] if base_name.endswith(".json") else base_name
    suffix = 1
    while os.path.exists(os.path.join(directory, "%s.%d.json" %
                                     (stem, suffix))):
        suffix += 1
    return os.path.join(directory, "%s.%d.json" % (stem, suffix))


def run_minimize_case(path, qcc, cc, timeout, env=None, kind=None,
                      minimize_time=5.0, max_evaluations=200,
                      corpus_dir=None):
    is_artifact = os.path.isdir(path)
    recorded_failure = None
    if is_artifact:
        metadata_path = os.path.join(path, "metadata.json")
        if not os.path.isfile(metadata_path):
            print("qcc fuzz: artifact metadata.json not found in %s" % path,
                  file=sys.stderr)
            return 2
        with open(metadata_path, encoding="utf-8") as handle:
            metadata = json.load(handle)
        input_data = metadata.get("input") or {}
        kind = input_data.get("kind") or kind
        if kind not in ("valid", "invalid", "mutated"):
            print("qcc fuzz: artifact does not identify its input kind",
                  file=sys.stderr)
            return 2
        source_path = os.path.join(path, "case.c")
        if not os.path.isfile(source_path):
            print("qcc fuzz: artifact case.c not found in %s" % path,
                  file=sys.stderr)
            return 2
        with open(source_path, encoding="utf-8") as handle:
            source = handle.read()
        failure_data = metadata.get("failure") or {}
        if failure_data.get("signature"):
            recorded_failure = FailureInfo(
                kind=failure_data.get("kind", kind),
                failure_class=failure_data.get("failure_class", ""),
                detail=failure_data.get("detail", ""),
                signature=failure_data.get("signature", ""),
                message=failure_data.get("message", ""),
            )
        recorded_corpus = metadata.get("corpus")
        if recorded_corpus is not None:
            expected = _normalize_snapshot(recorded_corpus)
            current = load_corpus(corpus_dir) if corpus_dir else \
                CorpusSnapshot(())
            try:
                verify_corpus_snapshot(expected, current)
            except CorpusMismatchError as error:
                print("qcc fuzz: %s" % error, file=sys.stderr)
                return 2
        input_case = FuzzInput(
            source=source,
            category=input_data.get("category", ""),
            kind=kind,
            iteration=int(input_data.get("iteration", 0)),
            case_index=int(input_data.get("case_index", 0)),
            mutation_index=int(input_data.get("mutation_index", -1)),
            origin=input_data.get("origin", "generated"),
            base_hash=input_data.get("base_hash", ""),
            operator=input_data.get("operator", ""),
            description=input_data.get("description", ""),
            tags=tuple(input_data.get("tags", ()) or ()),
            metadata=dict(input_data.get("metadata", {}) or {}),
        )
        output_dir = path
        source_name = "case.c"
    else:
        if not os.path.isfile(path):
            print("qcc fuzz: --minimize-case path does not exist: %s" % path,
                  file=sys.stderr)
            return 2
        if kind not in ("valid", "invalid", "mutated"):
            print("qcc fuzz: --minimize-case on a source file requires --kind",
                  file=sys.stderr)
            return 2
        with open(path, encoding="utf-8") as handle:
            source = handle.read()
        input_case = FuzzInput(
            source=source, category="", kind=kind, iteration=0, case_index=0)
        output_dir = os.path.dirname(os.path.abspath(path))
        source_name = os.path.basename(path)

    workdir = tempfile.mkdtemp(prefix="qcc-fuzz-min-original-")
    try:
        outcome = _run_oracle(input_case, workdir, qcc, cc, timeout, env)
        if outcome.passed or outcome.failure is None:
            print("qcc fuzz: original failure is not reproducible: %s" % path,
                  file=sys.stderr)
            return 1
        if recorded_failure is not None and \
                outcome.failure.signature != recorded_failure.signature:
            print("qcc fuzz: original failure signature changed: %s" %
                  path, file=sys.stderr)
            return 1
        failure = outcome.failure
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    predicate = make_minimize_predicate(
        input_case, qcc, cc, timeout, env, failure)
    result = minimize_source(
        source, predicate, time_budget=minimize_time,
        max_evaluations=max_evaluations)
    minimized_path = _unique_minimized_path(output_dir, source_name)
    _atomic_write_bytes(
        minimized_path, result.source.encode("utf-8"), overwrite=False)
    minimized_meta = _minimized_dict(result)
    minimized_meta["source"] = result.source
    minimized_meta["source_file"] = os.path.basename(minimized_path)
    if is_artifact:
        minimized_meta_path = _unique_metadata_path(
            output_dir, "minimized.json")
        _atomic_write_bytes(
            minimized_meta_path,
            _json_bytes({"minimized": minimized_meta}),
            overwrite=False)
    else:
        base = source_name
        if base.endswith(".c"):
            base = base[:-2]
        minimized_meta_path = _unique_metadata_path(
            output_dir, base + ".min.json")
        _atomic_write_bytes(
            minimized_meta_path,
            _json_bytes({
                "failure": {
                    "kind": failure.kind,
                    "failure_class": failure.failure_class,
                    "detail": failure.detail,
                    "signature": failure.signature,
                    "message": failure.message,
                },
                "minimized": minimized_meta,
            }),
            overwrite=False)
    print("qcc fuzz: minimized %s (improved=%s, evaluations=%d)" %
          (minimized_path, result.improved, result.evaluations))
    return 0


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
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--mutations", type=int, default=1)
    parser.add_argument("--category", default=os.environ.get("FUZZ_CATEGORY") or None)
    parser.add_argument("--max-failures", type=int, default=1)
    parser.add_argument("--artifacts", default=None)
    parser.add_argument("--corpus", default=None)
    parser.add_argument("--no-minimize", action="store_true")
    parser.add_argument("--minimize-time", type=float, default=5.0)
    parser.add_argument("--minimize-case", default=None)
    parser.add_argument("--kind", choices=("valid", "invalid", "mutated"),
                        default=None)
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
    if args.jobs < 1:
        print("qcc fuzz: --jobs must be at least 1", file=sys.stderr)
        return 2
    if args.mutations < 0:
        print("qcc fuzz: --mutations must be nonnegative", file=sys.stderr)
        return 2
    if args.max_failures < 0:
        print("qcc fuzz: --max-failures must be nonnegative",
              file=sys.stderr)
        return 2
    if args.minimize_time < 0:
        print("qcc fuzz: --minimize-time must be nonnegative",
              file=sys.stderr)
        return 2
    if args.category:
        categories = [name.strip() for name in args.category.split(",")
                      if name.strip()]
        if not categories:
            print("qcc fuzz: --category must name at least one category",
                  file=sys.stderr)
            return 2
        unknown = [name for name in categories if name not in CATEGORIES]
        if unknown:
            print("qcc fuzz: unknown category %s" % ", ".join(unknown),
                  file=sys.stderr)
            return 2
    else:
        categories = list(CATEGORIES)
    if args.replay is not None:
        if args.replay < 0 or args.replay >= max(args.iterations, 1):
            print("qcc fuzz: --replay must be within the iteration range",
                  file=sys.stderr)
            return 2
        indices = [args.replay]
    else:
        indices = list(range(args.iterations))
    env = _build_env(args.env)

    if args.minimize_case:
        return run_minimize_case(
            args.minimize_case, qcc, args.cc, args.timeout, env,
            kind=args.kind, minimize_time=args.minimize_time,
            corpus_dir=args.corpus)

    options = vars(args).copy()
    snapshot = load_corpus(args.corpus)
    manifest_snapshot = None
    if args.artifacts:
        manifest = load_campaign_manifest(args.artifacts)
        if manifest is not None:
            recorded = _normalize_snapshot(manifest.get("corpus", []))
            try:
                verify_corpus_snapshot(recorded, snapshot)
            except CorpusMismatchError as error:
                print("qcc fuzz: %s" % error, file=sys.stderr)
                return 2
            manifest_snapshot = recorded
    if args.replay is not None and manifest_snapshot is None and \
            args.corpus is not None:
        print("qcc fuzz: corpus snapshot mismatch: replay with --corpus "
              "requires a campaign manifest (--artifacts)",
              file=sys.stderr)
        return 2
    if args.artifacts:
        write_campaign_manifest(args.artifacts, args.seed, options, snapshot)
    if args.replay is not None:
        recorded = manifest_snapshot if manifest_snapshot is not None \
            else snapshot
        print("qcc fuzz: replay corpus snapshot: %s" %
              json.dumps(_snapshot_manifest(recorded), sort_keys=True))

    generator = ProgramGenerator(args.seed)
    scheduler = SeedScheduler()
    cases = build_cases(
        generator, args.seed, args.iterations, categories, args.mutations,
        scheduler, snapshot, replay_index=args.replay)
    workdir = tempfile.mkdtemp(prefix="qcc-fuzz-")
    passing_generated = []
    groups = []
    group_by_signature = {}
    failure_occurrences = 0
    total_cases = 0
    failures_exist = False
    cancel_token = WorkerCancellation()
    executor = ThreadPoolExecutor(max_workers=args.jobs)
    stopped = False
    completed = False
    try:
        offset = 0
        while offset < len(cases) and not stopped:
            batch = cases[offset:offset + args.jobs]
            offset += len(batch)
            submitted = []
            for case in batch:
                future = executor.submit(
                    _execute_case_worker, case, workdir, qcc, args.cc,
                    args.timeout, env, cancel_token)
                submitted.append((case, future))
            for case, future in submitted:
                if stopped:
                    try:
                        future.result()
                    except Exception:
                        pass
                    continue
                outcome = future.result()
                if outcome is None:
                    continue
                total_cases += 1
                if args.verbose:
                    print("fuzz: seed=%d case=%d category=%s kind=%s" %
                          (args.seed, case.iteration, case.category,
                           case.kind))
                if outcome.passed:
                    if case.kind == "valid" and case.origin == "generated":
                        passing_generated.append(case)
                    if args.replay is None and case.kind == "invalid" and \
                            (case.iteration + 1) % 10 == 0:
                        print("fuzz: seed=%d progress=%d/%d" %
                              (args.seed, case.iteration + 1,
                               args.iterations))
                    continue
                failure = outcome.failure or make_failure(
                    case.kind, "qcc-reject", "failed", "failed")
                failure_occurrences += 1
                group = group_by_signature.get(failure.signature)
                if group is None:
                    group = {
                        "failure": failure,
                        "input": case,
                        "count": 0,
                        "artifact": None,
                        "minimized": None,
                    }
                    groups.append(group)
                    group_by_signature[failure.signature] = group
                    print("qcc fuzz: FAIL seed=%d case=%d category=%s kind=%s: %s" %
                          (args.seed, case.iteration, case.category,
                           case.kind, failure.message))
                    print("--- source ---")
                    print(case.source)
                    print("--- end source ---")
                    print("reproduce: %s" % _reproduce_command(options, case))
                    if not args.artifacts:
                        print("artifacts: %s" % workdir)
                group["count"] += 1
                if args.max_failures > 0 and \
                        failure_occurrences >= args.max_failures:
                    stopped = True
                    cancel_token.cancel()
                elif args.replay is None and case.kind == "invalid" and \
                        (case.iteration + 1) % 10 == 0:
                    print("fuzz: seed=%d progress=%d/%d" %
                          (args.seed, case.iteration + 1, args.iterations))
        completed = True
    finally:
        cancel_token.cancel()
        executor.shutdown(wait=True)

    try:
        if args.corpus and args.replay is None and passing_generated:
            commit_corpus(args.corpus, passing_generated)

        for group in groups:
            if not args.no_minimize:
                predicate = make_minimize_predicate(
                    group["input"], qcc, args.cc, args.timeout, env,
                    group["failure"])
                group["minimized"] = minimize_source(
                    group["input"].source, predicate,
                    time_budget=args.minimize_time,
                    max_evaluations=200)
            if args.artifacts:
                group["artifact"] = write_artifact(
                    args.artifacts, group["input"], group["failure"],
                    snapshot, options, minimized=group["minimized"])
                print("artifact: %s" % group["artifact"])

        for group in groups:
            failure = group["failure"]
            representative = group["input"]
            print("qcc fuzz: signature=%s count=%d occurrences=%d "
                  "representative_case=%d category=%s kind=%s" %
                  (failure.signature, group["count"], group["count"],
                   representative.iteration, representative.category,
                   representative.kind))
            print("reproduce: %s" %
                  _reproduce_command(options, representative))
            if group["minimized"] is not None:
                minimized = group["minimized"]
                print("minimized: improved=%s evaluations=%d" %
                      (minimized.improved, minimized.evaluations))

        failures_exist = bool(groups)
        if failures_exist:
            return 1
        print("fuzz: ok (seed=%d, iterations=%d, cases=%d)" %
              (args.seed, len(indices), total_cases))
        return 0
    finally:
        keep_workdir = args.keep or (failures_exist and not args.artifacts)
        if keep_workdir:
            print("fuzz: workdir kept at %s" % workdir)
        else:
            shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
