# Grammar-Driven Parser Fuzz Suite Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a deterministic grammar-driven parser fuzz suite for qcc with a `make fuzz` target, without modifying qcc's parser.

**Architecture:** A Python generator module emits valid and malformed C programs from a seeded grammar. A Python runner compiles valid programs with qcc and GCC and compares runtime results, and verifies malformed programs are rejected cleanly. Makefile and testing docs expose and document the target.

**Tech Stack:** Python 3 standard library, GNU Make, qcc, GCC, existing C toolchain.

**Spec:** `docs/superpowers/specs/2026-12-22-fuzz-parser-design.md`

## Global Constraints

- Do not modify or replace qcc's existing parser.
- `make fuzz` defaults to a bounded deterministic run controlled by
  `FUZZ_SEED` and `FUZZ_ITERATIONS`.
- Use only Python 3 standard library dependencies.
- Generated valid programs must have defined behavior and deterministic output.

## Review Focus

- Deterministic reproduction: same seed and case must produce the same source.
- Timeout/signal handling: malformed inputs must never hang or crash qcc.
- Diagnostic cleanliness: sanitizer markers must fail a fuzz case.
- Unsupported-feature avoidance: valid generated cases must stay within qcc's
  existing C subset.
- Existing suites: parser and `make check-all` behavior must remain unchanged.

---

### Task 1: Add deterministic grammar-driven generator

**Files:**
- Create: `tools/fuzz_generator.py`
- Create: `tests/test_fuzz_generator.py` (Python unittest probe invoked by `make fuzz` or directly)

**Interfaces:**
- Consumes: Python standard library `random`, `dataclasses`
- Produces:
  - `ProgramGenerator(seed: int)`
  - `ProgramGenerator.valid_case(index: int, category: str | None = None) -> FuzzCase`
  - `ProgramGenerator.invalid_case(index: int, source: str | None = None) -> FuzzCase`
  - `FuzzCase` with `source: str`, `category: str`, `kind: str`
  - `CATEGORIES: tuple[str, ...]` covering expressions, literals, declarations, control flow, arrays, records, pointers, functions, globals, preprocessing, and conversions

- [ ] **Step 1: Write failing generator tests**

Write `tests/test_fuzz_generator.py` using `unittest` with tests:
- `test_deterministic_seed_and_case`: same seed/index/category yields identical source; different seed differs for at least one case.
- `test_valid_categories_cover_grammar`: every entry in `CATEGORIES` yields a case with `kind == "valid"` and nonempty source.
- `test_invalid_generation`: malformed cases have `kind == "invalid"` and differ from their valid source.

- [ ] **Step 2: Run generator tests to verify failure**

Run: `python3 -m unittest tests/test_fuzz_generator.py -v`
Expected: FAIL because `tools/fuzz_generator.py` does not exist.

- [ ] **Step 3: Implement `tools/fuzz_generator.py`**

Implement a seeded grammar generator that:
- Emits complete C99 source with `#include <stdio.h>` and `int main(void)`.
- Builds expressions from literals, identifiers, unary/binary operators, casts, parenthesized grouping, calls, casts, and conditional expressions with safe arithmetic (avoiding division/modulo by zero and UB shifts).
- Emits declarations and statements including globals, local variables, `if`/`else`, `for`, `while`, `do`, `switch`, `break`, `continue`, `return`, functions, pointers, arrays, structs, string literals, comments/whitespace, and simple preprocessing macros/conditionals.
- Produces valid programs whose output is deterministic and compares cleanly under GCC/qcc.
- Produces malformed cases by targeted deletion/duplication/truncation and malformed templates, never running qcc to decide validity during generation.

- [ ] **Step 4: Run generator tests to verify pass**

Run: `python3 -m unittest tests/test_fuzz_generator.py -v`
Expected: PASS.

### Task 2: Add execution runner with valid differential oracle and invalid rejection oracle

**Files:**
- Create: `tools/run_fuzz.py`

**Interfaces:**
- Consumes: `tools/fuzz_generator.py` API, qcc from `QCC_BUILD_DIR` or `--qcc`, GCC from `--cc`
- Produces:
  - CLI: `python3 tools/run_fuzz.py [--seed N] [--iterations N] [--qcc PATH] [--cc PATH] [--keep] [--replay N]`
  - Environment defaults: `FUZZ_SEED` (default `20261222`), `FUZZ_ITERATIONS` (default `40` valid cases), `FUZZ_TIMEOUT` (default `10`)
  - Exit 0 on all cases passing; nonzero with source/seed/case/category on failure
  - Runs malformed cases with `qcc -fsyntax-only`

- [ ] **Step 1: Write a failing runner smoke test**

Add a small unittest or shell check invoking `python3 tools/run_fuzz.py --seed 1 --iterations 1` expecting failure until the runner exists.

- [ ] **Step 2: Implement `tools/run_fuzz.py`**

Implement:
- Temporary work directory per case using `tempfile.TemporaryDirectory` unless `--keep`.
- Valid case oracle: write source, run GCC `-std=c99 -O0` compile and qcc compile; both must succeed; execute both binaries with timeout; require equal return codes and stdout; reject qcc stderr containing sanitizer markers.
- Invalid case oracle: run `qcc -fsyntax-only` with timeout; require nonzero exit, no signal death (`returncode < 0`), no sanitizer markers; ensure no output executable/object is created.
- Case selection cycles through `CATEGORIES` and includes both valid and malformed cases per iteration budget.
- On failure print seed, case index, category, source path or source text, and rerun command; exit nonzero. Do not leave temp files on success.

- [ ] **Step 3: Run runner with a bounded case set**

Run: `python3 tools/run_fuzz.py --seed 1 --iterations 4`
Expected: exit 0.

### Task 3: Add Makefile `fuzz` target and documentation

**Files:**
- Modify: `Makefile`
- Modify: `docs/testing.md`

**Interfaces:**
- Consumes: `tools/run_fuzz.py`
- Produces: `make fuzz` target invoking `QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_fuzz.py`

- [ ] **Step 1: Add `fuzz` to `.PHONY`, target depending on `qcc`, and forward environment variables**

Target runs `QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_fuzz.py`; Python reads `FUZZ_SEED`, `FUZZ_ITERATIONS`, and `FUZZ_TIMEOUT` from the environment.

- [ ] **Step 2: Document the target**

Add `make fuzz` to `docs/testing.md` targets table and layout section, including environment controls and bounded default behavior.

- [ ] **Step 3: Run generator self-test and Makefile fuzz target**

Run:
`python3 -m unittest tests/test_fuzz_generator.py -v`
`make fuzz`
Expected: all pass.

- [ ] **Step 4: Run regression verification**

Run: `make check-all`
Expected: exit 0; existing suites remain passing.
