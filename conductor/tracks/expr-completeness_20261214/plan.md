# Implementation Plan: Expression Completeness for Lowering

**Track ID:** expr-completeness_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [~] In Progress

## Overview

Add the missing expression forms to the parser and checker in three
independently verifiable phases: unary pointer operators and casts, then calls
and character constants, then the integration gate and handoff. Tasks are
sequential because they share `src/parser.c`, `src/semantics.c`,
`include/qcc/ast.h`, `src/ast.c` and `tools/run_tests.py`. Each task lands as
one Conventional Commit, and every phase ends with a verification block.
`focus NAME` means `make -B && python3 tools/run_tests.py Frontend.test_NAME`.

## Phase 0: Prerequisite Gate

Confirm the declarator raise is complete and record the extension points.

### Tasks

- [x] Task 0.1: Confirm `declarator-raise_20261214` is complete (all tasks
      `[x]`, its integration gate green, `make -B && make tests` green) and
      record the commit hashes and evidence; stop if it is not green.
- [x] Task 0.2: Recon the landed code and record the extension points
      (`parse_unary_expression` and `parse_postfix_expression` in
      `src/parser.c`, the `sizeof ( type-name )` lookahead, the `NODE_CALL`,
      `NODE_UNARY`, `NODE_TYPECAST` and `NODE_CONST` shapes in
      `include/qcc/ast.h`, the unary and call checking sites in
      `src/semantics.c`, `type_ptrto` / `type_ptrfrom` / `type_iseq`, and the
      statement-context pass including `NODE_NULL`). No code changes.

### Gate evidence (2026-12-14) — prerequisite NOT green

Recorded by the Phase 0 recon lane in `.superpowers/sdd/expr-completeness-phase0.md`
(git-ignored). Detached worktree at `370b8e4`:

- Raise commits present: `384f2c9`, `16f43dd`, `3470f0c`, `370b8e4`
- `make -B` exit 0; `make tests` exit 0 (`Ran 14 tests ... OK`)
- `./qcc test.c` exit 0, 14 stdout lines / 494 B, 0 stderr bytes
- `./scripts/verify_frontend.sh` exit 0 (`verify_frontend: all checks passed`)

Gate status: the end-of-pass oracle review (attempt 1 of 3) returned BLOCKED
with four blockers — block-scope `extern` binding and linkage, invalid integer
suffixes such as `1lul`, missing null-pointer-constant and `void *` assignment
conversions, and unrecorded gate evidence plus weak harness assertions — and
also found parser-built type leaks on checker-rejection paths, rejected
multi-declarator function declarations and unchecked shift folding. Lane M
(`ses_d879a7b0dffe96ZsjGEJJKCIPt`) is remediating those in `src/semantics.c`,
`src/parser.c` and `tools/run_tests.py`.

Task 0.1 therefore stays open, and Phase 1 must not start while Lane M owns

Gate closure (2026-12-15): `declarator-raise_20261214` is complete at `7192975` (plan `[x] Complete`, metadata `status: complete`, phases 3/3, tasks 5/5). Evidence: `make -B` 0, `make tests` 0 (14 tests), `./scripts/verify_frontend.sh` 0, `./qcc test.c` 494 bytes / md5 `88bebea0240e586be5d4a188ba99b9df` / 0 stderr bytes, and the 38-fixture four-family sweep at 35 agree / 3 deliberate divergences with zero stdout on every rejection. Gate report: `.superpowers/sdd/raise-gate-report.md`. Lanes M, N and O are finished, so Phase 1 may start.
those files. Extension points for every file this track touches are recorded
in the recon deliverable: the cast site in the primary `(` branch and the
shared `sizeof` type-name reader, `node->operand_type` as the cast target type,
`is_modifiable` and `SEM_DESIGNATOR` as the lvalue engine and the `&f` guard,
the `adopt_decl_type` ownership pattern from `check_sizeof`, exact-chain
`type_iseq` pointer equality, and the dead lexer escape decoders that Phase 2
must replace with checker-side decoding.

### Verification

- [x] Prerequisite evidence recorded with commit hashes and exact commands
- [x] Extension points recorded for every file this track will touch

## Phase 1: Unary Pointer Operators and Casts

### Tasks

- [ ] Task 1.1: Unary `&` and `*` - parse both in `parse_unary_expression`
      without disturbing multiplication or bitwise-and, type `&` as a pointer
      to the operand type for lvalue operands, type `*` as the pointee type as
      an lvalue, support chained dereference and assignment through a pointer,
      and reject non-lvalues, non-pointers and function designators with
      located diagnostics. Files: `src/parser.c`, `src/semantics.c`,
      `include/qcc/ast.h`, `src/ast.c`, `tools/run_tests.py`. Commit: "Type
      address-of and dereference expressions". focus `expr`.
- [ ] Task 1.2: Cast expressions - parse `( type-name ) expr` by reusing the
      `sizeof` type-name reader while keeping parenthesized expressions
      working, and type integer-to-integer, pointer-to-pointer,
      null-pointer-constant and `(void)` casts, rejecting aggregates, function
      types and out-of-subset targets with located "unsupported cast" wording.
      Files: `src/parser.c`, `src/semantics.c`, `include/qcc/ast.h`,
      `src/ast.c`, `tools/run_tests.py`. Commit: "Parse and type cast
      expressions". focus `expr`.
- [ ] Task 1.3: Add `Frontend.test_expr` fixtures for Tasks 1.1 and 1.2 with a
      gcc comparison for every fixture and zero stdout on rejection. Files:
      `tools/run_tests.py`. Commit: "Cover pointer operators and casts in the
      frontend tests". focus `expr`.

### Verification

- [ ] `focus expr` exits 0 with the new fixtures passing
- [ ] All existing test methods still green and `./qcc test.c` smoke output
      unchanged
- [ ] gcc accept/reject agreement on every new fixture, zero stdout on
      rejection

## Phase 2: Calls and Character Constants

### Tasks

- [ ] Task 2.1: Function call expressions - resolve the callee to a declared
      function, validate argument count and assignability against
      `param_types` for prototyped functions, propagate the return type, allow
      recursion and calls in both statement and expression position, reject
      undeclared callees and `void` calls used as values, and reject variadic,
      by-value-aggregate and function-pointer callees with located
      "unsupported ..." wording. Files: `src/parser.c`, `src/semantics.c`,
      `include/qcc/ast.h`, `src/ast.c`, `tools/run_tests.py`. Commit: "Type
      function call expressions". focus `call`.
- [ ] Task 2.2: Character constants - type ordinary character constants as
      `int` with the encoded value including standard escapes, and reject wide
      and UTF-prefixed character constants as unsupported. Files:
      `src/lexer.c` only if strictly required, `src/parser.c`,
      `src/semantics.c`, `tools/run_tests.py`. Commit: "Type character
      constants". focus `call`.
- [ ] Task 2.3: Extend the frontend tests with call and character-constant
      fixtures and a gcc comparison, keeping every existing method green and
      the smoke output unchanged. Files: `tools/run_tests.py`. Commit: "Cover
      calls and character constants in the frontend tests". focus `call`.

### Verification

- [ ] `focus expr` and `focus call` exit 0 with the new fixtures passing
- [ ] All existing test methods still green and `./qcc test.c` smoke output
      unchanged
- [ ] gcc accept/reject agreement on every new fixture, zero stdout on
      rejection

## Phase 3: Integration Gate and Handoff

### Tasks

- [ ] Task 3.1: Run the full gate and record evidence - `make -B`,
      `make tests`, `./scripts/verify_frontend.sh`, unchanged `./qcc test.c`
      smoke output, the separately built `tests/test_hashmap.c`, an ASAN+UBSAN
      build over the new fixtures, gcc agreement on every new fixture with
      zero stdout on rejection, and one integration program that uses a call
      with a pointer argument, address-of, dereference, a cast and a character
      constant, checked against both qcc and gcc. Commit: "Record the
      expression completeness integration gate".
- [ ] Task 3.2: Write the handoff note - supported expression subset, rejected
      constructs, the AST and type shapes lowering may rely on, and the exact
      reject-list amendments `ir-ssa_20261214` and `e2e-pipeline_20261214`
      need. Commit: "Document the supported expression subset".

### Verification

- [ ] `make -B`, `make tests` and `./scripts/verify_frontend.sh` exit 0
- [ ] ASAN+UBSAN build runs the new fixtures clean
- [ ] Integration program accepted by both qcc and gcc

## Final Verification

- [ ] All acceptance criteria in `spec.md` met
- [ ] Tests passing
- [ ] Documentation updated (if applicable)
- [ ] Ready for review

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
