# Implementation Plan: Aggregates and Enums

**Track ID:** aggregates-enums_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [ ] Not Started

## Overview

Extend the existing type layer and single-pass parser/checker with tagged
aggregates and enums. `struct field`, `ty_comp` and the `TYPE_STRUCT`,
`TYPE_UNION`, `TYPE_ENUM` kinds already exist, so the work is: add the missing
union/enum constructors and a field-append helper with target-profile layout,
teach `parse_decl_spec` and the declarator reader to read `struct`, `union`
and `enum` definitions, add tag scoping through `Symtab.tag`, type `.`/`->` by
member lookup, install enumerators as `int` constants, and reject the
out-of-scope shapes with located "unsupported" wording. Tasks run
sequentially because they share `src/parser.c`, `src/semantics.c`,
`src/type.c`, `src/ast.c` and `tools/run_tests.py`. Each task lands as one
Conventional Commit. Run `make -B` after any header or build-flag change, and
use `gcc -std=c99 -pedantic-errors -fsyntax-only` as the accept/reject oracle.

## Phase 0: Prerequisite Gate

Confirm the two blocking tracks have landed and record where this track
attaches to their code.

### Tasks

- [ ] Task 0.1: Confirm `declarator-raise_20261214` and `arrays-typedef_20261214` are complete (every task `[x]`, their integration gates green, `make -B && make tests` green), and record their commit hashes and gate evidence in this track. Stop if either is not green.
- [ ] Task 0.2: Recon the landed code and record the extension points: `parse_decl_spec` and the declarator reader entry points in `src/parser.c`; how declaration nodes record their spec `Type*`; the `NODE_SIZEOF` and `NODE_ARRAY`/`NODE_SUBSCRIPT` shapes; `type_array`, `type_iseq` and the typedef install/lookup API; `Symtab.tag` and scope entry/leave; the current `struct field` and `ty_comp` shape; how `src/ast.c` dumps and destroys each node kind. No code changes.

### Verification

- [ ] Gate evidence for both prerequisite tracks is recorded in this track, with commit hashes.
- [ ] `make -B` and `make tests` are green on the current HEAD before any source file changes.
- [ ] The recorded extension points name symbols, not line numbers, and match the code on disk.

## Phase 1: Aggregate Types, Parsing and Layout

Give the type layer union and enum constructors with a real member table and
target layout, then parse and check `struct` and `union` definitions.

### Tasks

- [ ] Task 1.1: Add union and enum constructors and a field-append helper to `include/qcc/type.h` and `src/type.c`, building on `TYPE_STRUCT`, `TYPE_UNION`, `TYPE_ENUM`, `ty_comp` and `struct field`. Record member name, type, index and offset; compute size and alignment from the profile bound by `type_bind_target`, never from the host compiler; leave `bitfield` and `index` zero; an incomplete aggregate carries no layout. Files: `include/qcc/type.h`, `src/type.c`.
- [ ] Task 1.2: Parse `struct` and `union` definitions in `src/parser.c`: optional tag, member list built from the existing specifier and declarator readers (scalars, pointers, arrays, typedef names, nested aggregates), and forward declarations (`struct S;`). Build `NODE_STRUCT` and `NODE_UNION` nodes carrying the tag and member list, add the missing dump and destroy cases in `src/ast.c`, and reject bitfields, flexible array members and anonymous members with located "unsupported" wording. Files: `src/parser.c`, `include/qcc/ast.h` (only if a payload field is needed), `src/ast.c`.
- [ ] Task 1.3: Check aggregate declarations in `src/semantics.c`: tag scoping and redeclaration per 6.7.2.3 through `Symtab.tag` (declared in the current scope, same-scope redefinition rejected, a forward declaration completed once, inner scopes may shadow), duplicate member names within one aggregate rejected, member types typed, completeness required wherever a complete type is needed, and the resolved aggregate `Type*` recorded on the declaration. Files: `src/semantics.c`, plus `include/qcc/symbol.h` and `src/symbol.c` only if a tag install/lookup helper is missing.
- [ ] Task 1.4: Add `Frontend.test_agg` to `tools/run_tests.py` covering tags, nested aggregates, forward declarations, layout sizes and alignment, and the reject cases; record the gcc comparison for every fixture. Files: `tools/run_tests.py`.

### Verification

- [ ] `make -B` exits 0 and `python3 tools/run_tests.py Frontend.test_agg` exits 0.
- [ ] `make tests` is green: every pre-existing test method still passes.
- [ ] `./qcc test.c` from the repo root prints the unchanged AST smoke output.
- [ ] gcc accepts and rejects exactly the same fixtures as qcc, and every rejecting fixture prints nothing on stdout and exits nonzero with a located `path:line:column: error:`.

## Phase 2: Member Access and Enums

Type `.` and `->` by member lookup and add enum declarations with enumerators
usable as integer constants.

### Tasks

- [ ] Task 2.1: Type `.` and `->` in `src/semantics.c` by member lookup over the aggregate's member table, yielding the member type; reject unknown members, a non-aggregate `.` operand and a non-pointer-to-aggregate `->` operand with located diagnostics; make `sizeof` on an aggregate and on a member yield the target layout size and reject incomplete types where completeness is required. Files: `src/semantics.c`.
- [ ] Task 2.2: Parse and check `enum` declarations: enumerator list with implicit and explicit values per 6.7.2.2, enumerators installed as `int` constants in the ordinary scope and usable wherever a constant expression is required (case labels, array bounds, initializers), duplicate enumerator names in one scope rejected, enum tag scoping shared with the aggregate tag scope, and the enum type recorded as a documented target-profile integer type. Files: `src/parser.c`, `src/semantics.c`, `include/qcc/type.h` and `src/type.c` if needed.
- [ ] Task 2.3: Add `Frontend.test_enum` plus member-access fixtures to `tools/run_tests.py` with gcc comparison, keeping the existing tests and the smoke output unchanged. Files: `tools/run_tests.py`.

### Verification

- [ ] `make -B` exits 0, `python3 tools/run_tests.py Frontend.test_enum` exits 0, and `make tests` is green.
- [ ] `./qcc test.c` smoke output is unchanged.
- [ ] gcc agreement holds for every new fixture, with zero stdout and nonzero exit on rejection.

## Phase 3: Rejections, Integration Gate and Handoff

Close the remaining reject paths, run the whole-project gate, and write the
handoff note that `ir-ssa_20261214` needs.

### Tasks

- [ ] Task 3.1: Reject the remaining out-of-scope aggregate shapes with located "unsupported" wording and zero stdout: by-value aggregate assignment, passing aggregates as arguments, returning aggregates, brace and designated initializers for aggregates, qualified members, `_Static_assert` and `offsetof`. Verify that no partial AST is dumped on rejection. Files: `src/semantics.c`, `src/parser.c` if a parse-level rejection is needed.
- [ ] Task 3.2: Run the full integration gate: `make -B`, `make tests`, `./scripts/verify_frontend.sh`, `./qcc test.c`, the separately built `tests/test_hashmap.c`, and an ASAN+UBSAN build over the touched modules. Add one integration program with a tagged struct holding an array member and a pointer member, a union, an enum used in a case label and an array bound, `.` and `->` access and `sizeof`, and check it against both qcc and gcc.
- [ ] Task 3.3: Write the handoff note: supported aggregate and enum subset, rejected constructs, the AST and type shapes lowering needs (member table with offsets, aggregate size and alignment, enumerator values and types), and the exact reject-list amendment for `ir-ssa_20261214`.

### Verification

- [ ] Every gate command exits 0, and the ASAN+UBSAN build reports no errors on the new modules.
- [ ] The integration program is accepted by both qcc and gcc, and its reject variants are rejected by both with zero stdout from qcc.
- [ ] The handoff note names the reject-list changes `ir-ssa_20261214` must make.

## Final Verification

- [ ] All acceptance criteria in [spec.md](./spec.md) are met.
- [ ] Tests passing: `make -B`, `make tests`, `./scripts/verify_frontend.sh`, `./qcc test.c`, `tests/test_hashmap.c`.
- [ ] Documentation updated: handoff note written, plus any docs touched by the supported subset.
- [ ] Ready for review.

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
