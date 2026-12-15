# Implementation Plan: Arrays and Typedef

**Track ID:** arrays-typedef_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [ ] Not Started

## Overview

The frontend gains array declarators with subscript typing and decay, and
`typedef` declarations with scope-resolved typedef names. Work builds on the
declarator reader, `sizeof` support and recorded spec types delivered by
`declarator-raise_20261214`, so that track must be complete first.

Tasks run sequentially: they share `src/parser.c`, `src/semantics.c`,
`src/type.c`, `include/qcc/type.h`, `include/qcc/symbol.h` and
`tools/run_tests.py`. Each task ends with one Conventional Commit (`feat:`,
`test:`, `docs:`, `chore:`), a minimal diff and no drive-by reformatting. Run
`make -B` after any header or build-flag change. gcc
(`gcc -std=c99 -pedantic-errors -fsyntax-only`) is the accept/reject oracle
for every fixture; qcc rejections must produce zero stdout and a nonzero exit.

## Phase 0: Prerequisite Gate

Confirm the blocking track landed and record where this track attaches to it.

### Tasks

- [ ] Task 0.1: Confirm `declarator-raise_20261214` is complete — all phases
      and tasks marked `[x]` in its plan, its integration-gate evidence
      recorded (`./scripts/verify_frontend.sh` green, gcc agreement, sanitizer
      sweep) and `make -B && make tests` green at its final commit. Record the
      commit hash and gate evidence in this track's index. If the gate is not
      green, stop and report instead of starting Phase 1.
- [ ] Task 0.2: Recon the landed code and record the extension points in this
      plan: the declarator reader entry points in `src/parser.c`, how
      declaration nodes record their spec `Type*`, the `sizeof` node shape,
      and the current shapes of `type_array`, `type_iseq`, `scope->typeref`,
      `NODE_ARRAY` and `NODE_SUBSCRIPT`. Note any deviation from the spec's
      assumptions before implementing.

### Verification

- [ ] Gate evidence recorded (commit hash, commands, exit codes); the raise's
      test methods and the `./qcc test.c` smoke output are unchanged.
- [ ] Extension points written down; no code changed in this phase.

## Phase 1: Array Declarators and Subscript Typing

Parse array declarators, type subscripts, and apply array-to-pointer decay.

### Tasks

- [ ] Task 1.1: Array declarator suffixes. Extend the declarator reader in
      `src/parser.c` with `[` constant-expression `]` suffixes, including
      multi-dimensional arrays, and build `TYPE_ARRAY` types through
      `type_array`. Construct `NODE_ARRAY` declarator nodes as needed and
      record element type, length and the resolved type on declaration nodes.
      Adjust array parameters to pointer (6.7.5.3p7). Reject non-constant,
      zero and negative bounds with located diagnostics, and reject
      variable-length arrays, incomplete arrays (except the adjusted parameter
      form) and flexible array members with explicit located wording. Add an
      array predicate in `src/type.c` / `include/qcc/type.h` without changing
      existing predicates.
- [ ] Task 1.2: Subscript typing, decay and `sizeof`. In `src/semantics.c`,
      type `NODE_SUBSCRIPT` so `a[i]` on an array or pointer yields the
      element type with an integer index, and reject non-pointer, non-array
      operands and non-integer indices with located diagnostics. Apply
      array-to-pointer decay (6.3.2.1p3) wherever an array appears as an
      operand, excluding the `sizeof` operand. Make `sizeof` on an array yield
      element count times element size and on a subscripted element the
      element size.
- [ ] Task 1.3: Array fixtures and gcc comparison. Add `Frontend.test_array`
      to `tools/run_tests.py` covering accept cases (one- and multi-dimensional
      arrays, arrays of pointers, pointers to arrays, array parameters,
      subscript, decay in arguments and assignments, `sizeof` on arrays and
      elements) and reject cases (non-constant, zero and negative bounds, VLA,
      incomplete arrays, flexible members, non-integer index, non-array
      operand). Compare every fixture against gcc and record the results.

### Verification

- [ ] `make -B` exits 0 and `python3 tools/run_tests.py Frontend.test_array`
      exits 0.
- [ ] `make tests` exits 0 with every existing test method green.
- [ ] `./qcc test.c` smoke output is unchanged.
- [ ] gcc accepts and rejects exactly the same array fixtures; qcc rejections
      print nothing on stdout and exit nonzero.

## Phase 2: Typedef Declarations and Names

Add typedef declarations and scope-resolved typedef names.

### Tasks

- [ ] Task 2.1: Typedef name table. Add a public typedef install and lookup
      API in `include/qcc/symbol.h` and `src/symbol.c` on top of the per-scope
      `scope->typeref` map, with exact-key lookup and scope chaining. Enforce
      6.7p3: a typedef name may be redefined in the same scope with a
      compatible type (via `type_iseq`) and is rejected with a located
      diagnostic otherwise; inner scopes may shadow outer typedef names. Keep
      the built-in type names intact.
- [ ] Task 2.2: Typedef in the parser and checker. Consume `typedef` as a
      storage class in `parse_decl_spec`, install typedef names for ordinary
      declarations at file and block scope, and treat an identifier that names
      a typedef in the current scope as a type specifier (including when the
      same identifier is shadowed by an object declaration). Support typedefs
      of pointer and array types, and typedef names in declarations,
      parameters, casts and `sizeof (T)`. Reject typedefs of function types
      and function pointers, and qualifiers, with explicit located wording.
- [ ] Task 2.3: Typedef fixtures and gcc comparison. Add
      `Frontend.test_typedef` to `tools/run_tests.py` covering accept cases
      (file- and block-scope typedefs, pointer and array typedefs, typedef
      names in parameters, casts and `sizeof`, compatible redefinition,
      shadowing, identifier shadowed by an object) and reject cases
      (incompatible redefinition, typedef of a function type, function
      pointer, qualified types). Compare every fixture against gcc and record
      the results.

### Verification

- [ ] `make -B` exits 0 and `python3 tools/run_tests.py Frontend.test_typedef`
      exits 0.
- [ ] `make tests` exits 0 with every existing test method green.
- [ ] `./qcc test.c` smoke output is unchanged.
- [ ] gcc accepts and rejects exactly the same typedef fixtures; qcc
      rejections print nothing on stdout and exit nonzero.

## Phase 3: Integration Gate and Handoff

Validate the reconciled state once and hand the result to the IR track.

### Tasks

- [ ] Task 3.1: Run the full gate on the reconciled state and record the
      evidence: `make -B`, `make tests`, `./scripts/verify_frontend.sh`,
      `./qcc test.c` smoke output, the separately built
      `tests/test_hashmap.c`, and an ASAN+UBSAN build over the modules touched
      by this track and the repro corpus. Add one integration program that
      combines arrays, a typedef, a pointer parameter, `sizeof` and a loop
      with `break`/`continue`, and check it against both qcc and gcc.
- [ ] Task 3.2: Handoff note. Document in this track's index the supported
      array and typedef subset, the rejected constructs, and the AST and type
      shapes that IR lowering can consume (element type, length, resolved
      declaration types). List the exact reject-list amendment that
      `ir-ssa_20261214` needs so its Phase 0 gate can be updated when that
      track resumes.

### Verification

- [ ] Every command above exits 0 with recorded output; sanitizer build is
      clean.
- [ ] The integration program is accepted by both qcc and gcc.
- [ ] The handoff note is written and names the `ir-ssa_20261214` amendment.

## Final Verification

- [ ] All acceptance criteria in [spec.md](./spec.md) are met.
- [ ] Tests pass (`make tests`, the two new test methods, the hashmap test).
- [ ] Documentation updated where applicable (supported subset and rejected
      constructs).
- [ ] Ready for review.

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
