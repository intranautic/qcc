# Codebase ownership audit and proposed refactor

Status: first implementation wave approved; implementation in progress.

## Goal and preservation contract

Improve locality and ownership without rewriting the compiler or adding features.
Preserve CLI behavior, exported interfaces, diagnostics, target compatibility,
instruction bytes, object contents, optimization ordering and failure behavior.
Keep QBE removed. Preserve the existing uncommitted octal parser fix.
Correctness fixes are separate, regression-tested changes, not hidden inside
behavior-preserving refactors.

## Audit scope and evidence limits

Five read-only agents surveyed the frontend/preprocessor, IR/optimization,
native backend, driver/platform lifecycle, and build/tests/documentation.
They followed key ownership and call chains and inspected associated tests.
This is a repository-wide architecture survey, not an exhaustive correctness
proof of every function or fixture.

The coordinator ran `make -s -j4 check` successfully before structural changes,
including 34 E2E tests. Agents did not execute tests. Native Windows behavior
and sanitizer results have not been verified during this audit.

## Findings

### Frontend and preprocessing

* `src/preprocess.c` and `src/include.c` duplicate ordinary-line processing and
  line-delta application. Private declarations are repeated in callers rather
  than owned by a shared internal header.
* Parser-created types are adopted by semantics later. Parse-failure cleanup
  and the lifetime of otherwise unreachable types need focused investigation.
* Predicate types and directive conditional state are mutable process-global
  data. Making these per-compilation requires deciding whether public struct
  layouts can change; it is not a mechanical private refactor.
* Reported aggregate identity, directive expansion, LLP64 builtin types,
  literal spelling and symbol-removal defects remain static findings, not
  independently reproduced conclusions.

### IR and optimization

* `src/unit.c` repeats `cfg_build` before `ssa_verify`, whose CFG construction
  appears to subsume the earlier check. Compare failure diagnostics before
  removing any gate.
* Per-function lowering cleanup is distributed between function and module
  paths in `src/lower.c`.
* Phi mutation and optimizer field writes do not consistently own function
  version invalidation. Existing analysis caches depend on that version.
* Failure atomicity varies among passes despite existing transaction support.
* Reported loop-vectorizer use/guard defects, stale analysis consumers and
  verification-sequencing gaps need isolated regression tests.

### Native backend

* `src/x86_lower.c` mirrors private section sizes in `src/x86_object.c`.
  `x86_assemble_helpers_at` relies on the caller's exact text offset because
  the object interface has no size query.
* `src/x86_asm.c` rewrites encoded NEG bytes to implement INC/DEC and owns
  separate local-label fixups. Instruction encoding belongs in the encoder.
* Symbol caches are duplicated, but consolidating them changes undefined/
  defined-symbol contracts and is higher risk than section-size ownership.
* Static findings concerning relocation policy, duplicate symbols and helper
  append atomicity need separate validation.

### Driver and platform

* `src/main.c` repeats temporary-output creation, commit and abort logic.
  Output naming and input-collision checking are separate calculations.
* Confirmed using an isolated temporary directory: `qcc -c -x c input.o`
  exits successfully and replaces the source input with an ELF object.
* Include-root discovery dominates configuration parsing; extraction should
  preserve search order and platform behavior.
* Reported logger routing/lifecycle and Windows path/quoting defects remain
  static findings. Native Windows execution is required for platform claims.

### Build, tests and documentation

* POSIX, Windows and sanitizer probe inventories have separate owners and
  have drifted. Windows intentionally excludes POSIX-dependent probes.
* Confirmed: `tools/run_ir.py:check_ssa` accepts a block-empty first function
  followed by a valid nonempty function. The reproduction must use dump
  headers such as `function w $a() {`, not `function @a() {`.
* Public build documentation describes absent Autotools files; Windows probe
  documentation contradicts the current portable assembler test.
* Historical plans and empty placeholders are not deletion targets merely
  because they are old or unused. Correct current guidance; label history.

## Recommended approach

Prefer incremental consolidation at existing owners over a rewrite or
size-driven file splitting. Leave working ownership alone. Do not introduce
generic services, dependencies or public extension points.

### First implementation wave

1. **Preprocessor internal contract:** introduce one private declarations
   header and one line-delta implementation. Preserve expansion, directive
   ordering and diagnostics. Defer merging whole processing loops until the
   smaller extraction is verified.
2. **Object-owned section sizes:** add a read-only size query, replace lowering
   counters with object queries, and preserve existing assembler entry points.
   Offset validation, if added, is a separate tested correctness change;
   retain the existing no-helper passthrough contract.
3. **Driver output lifecycle:** use one output-plan calculation, then give
   temporary-output commit/abort a single owner. Preserve destination modes,
   existing destinations on failure, tool invocation and cleanup ordering.
   Input-collision rejection is a separate regression fix.

These tracks have disjoint implementation files. Integrate and verify one
ownership change at a time; do not run full build gates concurrently with edits.

### Subsequent waves

* Make encoder instruction ownership complete without changing emitted bytes.
* Consolidate lowering function-state cleanup and IR mutation ownership.
* Establish one test inventory with explicit platform exclusions, and correct
  current build/test documentation.
* Decide public layout/reentrancy compatibility before changing type pools,
  per-Lexer conditional state or process-global target binding.

## Verification and stop conditions

* Establish focused interface tests before each structural edit.
* For each correctness fix, observe a regression fail on the original code.
* Compare preprocessing output, diagnostics, IR and encoded/object bytes as
  applicable; existing success tests alone do not prove behavior preservation.
* Run affected unit probes and E2E cases after each ownership move.
* Final gate: `make check`, `git diff --check`, and relevant sanitizer coverage.
  Inspect the sanitizer probe inventory before claiming backend coverage.
* Native Windows tests are required before claiming Windows parity.
* Independently review integrated changes and report unverified findings.
* Stop after the approved wave; defer speculative and compatibility-changing
  work rather than treating the audit as permission for an unbounded rewrite.
