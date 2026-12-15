# Implementation Plan: IR Lowering and SSA Construction

**Track ID:** ir-ssa_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [~] In Progress

## Overview

Build the middle end in five independently verifiable phases: an IR data
model with a textual dump, AST-to-IR lowering, CFG construction, Braun-style
SSA construction, then CLI integration and the full gate. The track is blocked
on the declarator/type-model raise; Phase 0 exists only to confirm that
prerequisite and is not implementation work.

Module ownership: IR data model and printer in `include/qcc/llir.h` and
`src/llir.c`; CFG in `include/qcc/cfg.h` and `src/cfg.c`; SSA in
`include/qcc/ssa.h` and `src/ssa.c`; lowering entry point and wiring in
`src/unit.c` and `src/main.c`. No new module is added unless an existing file
passes ~1600 lines.

## Phase 0: Prerequisite Gate

Confirm the declarator/type-model raise has landed before any lowering work.

### Tasks

- [x] Task 0.1: Confirm `docs/superpowers/plans/2026-12-14-declarators.md` is
      fully implemented on the working branch: multi-token specifiers with
      `long long`, pointer declarators, storage classes, `sizeof`,
      `has_prototype`, statement validation, recorded spec types on AST nodes.
- [x] Task 0.2: Record the green gate evidence for that plan (exact commands
      and exit codes) in this track's notes; if it is not green, stop the
      track and report the gap instead of starting Phase 1.

### Gate evidence (2026-12-14) — NOT green

Checked at HEAD `1aa7c3e`. Commands (read-only, all exit 0):
`git log --oneline -8`;
`git show HEAD:src/semantics.c | sed -n '1300,1345p'`;
`git show HEAD:src/semantics.c | grep -nE 'declaration_spec|decl_storage_class'`;
`git show HEAD:src/parser.c | grep -n 'node->type = '`;
`grep -nE '^- \[.\] Task' conductor/tracks/declarator-raise_20261214/plan.md`.

Landed and verified: `384f2c9` multi-token specifiers and `long long`;
`16f43dd` pointer declarators, storage classes and `has_prototype`;
`3470f0c` `sizeof` and shift typing. Each passed `make -B`, its focus test,
`make tests`, the `./qcc test.c` smoke dump and the gcc oracle comparison.

Missing, so the gate fails:

- Statement validation. At HEAD `src/semantics.c` returns immediately for
  `NODE_GOTO`, `NODE_BREAK` and `NODE_CONTINUE` (lines 1325-1328) and checks
  `NODE_CASE` with no enclosing-`switch`, duplicate-constant or
  constant-operand rule (lines 1314-1318). SDD Task 12 is raise Task 2.2 and
  is still in flight, with no commit on the branch.
- Recorded spec types. The parser records `node->type` (`src/parser.c:610`),
  but the checker still rescans pp-tokens through `declaration_spec`
  (`src/semantics.c:157`, used at 909 and 1080) and `decl_storage_class`
  (`src/semantics.c:213`, used at 1163); Task 12 removes both.
- The raise's integration gate (raise Task 3.1: `verify_frontend.sh`, gcc
  comparison over all four families, integration program, ASAN+UBSAN sweep,
  oracle end-of-pass gate) has not run.

Verdict: stop the track here. Phase 1 was not started.

### Gate review addendum (2026-12-14) — prerequisite still red

The raise's end-of-pass oracle review (attempt 1 of 3, session
`ses_d87a3c690ffe8LEWzxRN1PULMQ`) returned BLOCKED: block-scope `extern`
binding and linkage, invalid integer suffixes such as `1lul`, missing
null-pointer-constant and `void *` assignment conversions, and unrecorded gate
evidence with weak harness assertions; plus parser-built type leaks on
checker-rejection paths, rejected multi-declarator function declarations and
unchecked shift folding. Lane M (`ses_d879a7b0dffe96ZsjGEJJKCIPt`) is
remediating those in `src/semantics.c`, `src/parser.c` and
`tools/run_tests.py`.

The oracle also found this track's prerequisite statement too weak: the checked
AST cannot yet contain function calls, unary `&` or `*`, casts, character
constants or string literals, and pointer values cannot be formed, dereferenced
or null-assigned. `expr-completeness_20261214` must therefore complete before
the lowering phases that need calls and pointer values (Phase 2 onward); Phase 1
(IR data model and printer) does not depend on it.


Gate closure (2026-12-15): the declarator/type-model raise is complete at `7192975` (plan `[x] Complete`, metadata `status: complete`, phases 3/3, tasks 5/5) and its integration gate is closed — `make -B` 0, `make tests` 0 (14 tests), `./scripts/verify_frontend.sh` 0, `./qcc test.c` 494 bytes / md5 `88bebea0240e586be5d4a188ba99b9df` / 0 stderr bytes, and a 38-fixture four-family sweep at 35 agree / 3 deliberate divergences with zero stdout on every rejection; gate report `.superpowers/sdd/raise-gate-report.md`. The earlier "NOT green" evidence and the attempt-2 addendum above are superseded: recorded spec types and jump-statement validation are present, so this prerequisite gate is green and Phase 1 may start. `expr-completeness_20261214` must still complete before Phase 2 (lowering), because the checked AST has no calls, `&`, `*`, casts or character constants yet.
### Verification

- [x] Prerequisite gate evidence recorded; AST nodes expose recorded spec
      types and jump-statement validation.

## Phase 1: IR Data Model and Printer

Define the QBE-shaped three-address IR and a textual dump, with no lowering
yet.

### Tasks

- [ ] Task 1.1: Replace the stub in `include/qcc/llir.h` with the IR data
      model: module, function, basic block, instruction, value and type
      (integer widths `w`/`l`, pointer, plus the widths QBE needs later),
      with documented ownership rules.
- [ ] Task 1.2: Implement the builder API in `src/llir.c`: new function, new
      block, new temporary, append instruction, set terminator, plus a single
      teardown path that frees a whole module.
- [ ] Task 1.3: Implement the textual printer (QBE-like syntax: typed
      temporaries, labelled blocks, explicit terminators) and a module-level
      dump entry point.
- [ ] Task 1.4: Add a `tools/run_tests.py` selection that builds small IR
      modules by hand, prints them and asserts the exact text, including
      teardown under error paths.

### Verification

- [ ] `make -B` exits 0; the new IR selection passes; `make tests` and the
      `./qcc test.c` smoke test are unchanged and green.

## Phase 2: AST-to-IR Lowering

Lower a checked AST into the IR for the supported subset, function by
function, without SSA or CFG analysis yet.

### Tasks

- [ ] Task 2.1: Lower functions: prototype parameters, locals, storage
      classes and the type mapping from the LP64 target profile; address-never-
      taken locals become IR values, address-taken locals and static objects
      stay in memory.
- [ ] Task 2.2: Lower expressions: constants, identifiers, binary and unary
      operators, assignment, ternary, casts, folded `sizeof`, pointer
      address-of and dereference, and calls.
- [ ] Task 2.3: Lower statements: blocks, `if`/`else`, `while`, `for`, `do`,
      `return` and expression statements.
- [ ] Task 2.4: Lower jumps: `break`, `continue`, labels with `goto`, and
      `switch`/`case`/`default` into blocks with explicit terminators.
- [ ] Task 2.5: Reject every unsupported construct (arrays, aggregates, enums,
      `typedef`, function pointers, qualifiers, floating point, variadics)
      with a located `path:line:column: error:` diagnostic and zero stdout
      bytes; never emit a partial module.
- [ ] Task 2.6: Add lowering fixtures to `tools/run_tests.py`: one per
      construct family, asserting IR text, plus reject fixtures asserting the
      diagnostics contract.

### Verification

- [ ] `make -B` and `make tests` exit 0; every supported fixture lowers to the
      expected IR text; every unsupported fixture rejects with zero stdout
      bytes; frontend suite shows no regression.

## Phase 3: CFG Construction

Turn a lowered function into a control-flow graph of basic blocks with
explicit terminators and edges.

### Tasks

- [ ] Task 3.1: Define the CFG structure in `include/qcc/cfg.h` and
      `src/cfg.c`: blocks, terminators, successor and predecessor edges, entry
      block, and a teardown path.
- [ ] Task 3.2: Build the CFG from the lowered function and normalize it:
      single entry, no unreachable orphan blocks, every block ends in exactly
      one terminator.
- [ ] Task 3.3: Add a CFG dump (blocks with their predecessors and
      terminators) and tests asserting edges and reachability for loops,
      `switch`, `goto` and early `return`.

### Verification

- [ ] `make -B` and `make tests` exit 0; CFG tests assert successor and
      predecessor symmetry and full reachability from the entry block.

## Phase 4: SSA Construction

Convert the CFG to SSA form with Braun et al. simple construction.

### Tasks

- [ ] Task 4.1: Implement `src/ssa.c` and `include/qcc/ssa.h`: sealed-block
      handling, incomplete phis, phi insertion and variable renaming in one
      walk, with no dominance-frontier pre-pass.
- [ ] Task 4.2: Implement dominance computation and a verification routine
      that checks every use is dominated by its definition; expose it for
      tests.
- [ ] Task 4.3: Add SSA tests: phi placement on loops and branches, renaming
      through `switch` and `goto`, dominance property asserted on every
      fixture, and address-taken objects confirmed not promoted.

### Verification

- [ ] `make -B` and `make tests` exit 0; the dominance verifier passes on
      every SSA fixture; no non-SSA definition survives in a promoted
      variable.

## Phase 5: Integration and Gate

Wire the middle end into the compiler driver and run the full gate.

### Tasks

- [ ] Task 5.1: Add `--dump-ir` through `Config`/`config_parse` in `src/config.c` / `include/qcc/config.h` and the `src/main.c` mode switch (`driver-options_20261214` owns argv parsing); with no flag
      the output stays the AST dump, byte-for-byte.
- [ ] Task 5.2: Run lowering, CFG construction and SSA after `semantics_check`
      in `src/unit.c`, preserving the failure contract: on any error, nothing
      on stdout, located diagnostic on stderr, positive exit status.
- [ ] Task 5.3: Run the full gate: `make -B`, `make tests`,
      `./scripts/verify_frontend.sh`, the `./qcc test.c` smoke test, the
      separately built `tests/test_hashmap.c`, and an ASAN+UBSAN build over
      the new modules; record exact commands and exit codes.
- [ ] Task 5.4: Document the IR and the `--dump-ir` flag in `docs/` with the
      supported subset and the rejected constructs.

### Verification

- [ ] All gate commands exit 0 with no frontend regression; sanitizer build
      reports zero issues; documentation matches the implemented behaviour.

## Final Verification

- [ ] All acceptance criteria in [spec.md](./spec.md) met
- [ ] Tests passing (`make -B`, `make tests`, `verify_frontend.sh`, smoke)
- [ ] Documentation updated
- [ ] Ready for review

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
