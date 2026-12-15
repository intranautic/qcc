# Implementation Plan: End-to-End Compile Pipeline

**Track ID:** e2e-pipeline_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [ ] Not Started

## Overview

Wire the finished pieces into one pipeline behind explicit driver modes. The
frontend already produces a checked AST (`unit_compile`, which runs
`semantics_check`); `ir-ssa_20261214` lowers that AST to SSA IR and owns the
`--dump-ir` dump; `qbe-emit_20261214` owns the QBE IL builder and printer; this
track adds the mode dispatch, the toolchain runner (`qbe` then `cc`), the
end-to-end fixture suite and a `make e2e` target. The no-flag AST dump stays
byte-identical so the workflow smoke test and `ir-ssa_20261214` keep their
contracts. Tasks run sequentially because they share `src/main.c`,
`src/config.c`, `src/unit.c` and `tools/`; each task is one Conventional
Commit; `make -B` follows every header or flag change; the oracle is
`gcc -std=c99 -O0` for runs and `gcc -std=c99 -pedantic-errors -fsyntax-only`
for rejects.

## Phase 0: Prerequisite Gate

Confirm the three component tracks are complete before any wiring, then record
the exact extension points the wiring depends on. Phase 0 changes no code.

### Tasks

- [ ] Task 0.1: Confirm `driver-options_20261214`, `ir-ssa_20261214` and `qbe-emit_20261214` are complete (all tasks `[x]`, their gates green, `make -B && make tests` green), record the commit hashes and the command evidence in this track, and stop the track if any of the three is not green.
- [ ] Task 0.2: Recon the landed code and record the extension points: `Config`, `config_parse`, `config_usage`, the `CONFIG_*` status set and `config->error_opt` / `inputs` / `input_count`; `unit_compile` and `semantics_check` in `src/unit.c` / `include/qcc/unit.h` (the unit embeds `Config config`); the lowering entry point and the `--dump-ir` dump function from `ir-ssa_20261214`; the emitter API in `include/qcc/codegen.h`; the supported subset from the `ir-ssa_20261214` handoff note; and the `qbe -h` and `cc` interfaces. No code changes.

### Verification

- [ ] Gate evidence with commit hashes and exact commands plus exit codes is recorded in this track for all three prerequisite tracks.
- [ ] The extension-point list names concrete symbols and files, and the supported subset is quoted from the landed handoff note rather than restated from memory.
- [ ] No source file was modified in this phase (`git status` shows only Conductor state).

## Phase 1: Driver Modes and Option Behavior

Turn the options the driver currently only recognizes into real modes, without
disturbing the existing help, version, usage-error and AST-dump behavior.

### Tasks

- [ ] Task 1.1: Extend option parsing in `src/config.c` / `include/qcc/config.h` with `-o FILE`, `-S`, `-c`, `-E`, `--dump-ir`, `-I DIR` (repeatable) and `--keep-temps`, add a mode field on `Config`, and remove the `CONFIG_UNIMPLEMENTED` rejection for exactly the options this track implements while keeping it for anything still unimplemented; preserve `--help`/`-h`, `--version`, `--`, the usage errors (exit 2) and stop-at-first-failing-input.
- [ ] Task 1.2: Implement mode dispatch in `src/main.c`: no mode flag and no `-o` keeps today's byte-identical AST dump; `-E` prints the preprocessed token stream; `--dump-ir` prints the IR from the lowering track's dump; `-S` writes assembly; `-c` writes an object; `-o` links an executable; default output names are `<basename>.s` and `<basename>.o` when `-o` is absent; every failure keeps zero stdout, a located diagnostic on stderr, a positive exit and no output artifact.
- [ ] Task 1.3: Extend `tests/test_config.c` for the new options (parsing, mode selection, default output names, `--` handling, `-I` accumulation, and that the newly implemented options no longer report `option not implemented yet`), keeping the existing cases green.

### Verification

- [ ] `make -B` exits 0 and the separately built `tests/test_config.c` passes.
- [ ] `./qcc test.c` still prints the unchanged AST dump with empty stderr and exit 0.
- [ ] Each new option selects the documented mode, and an option that is still unimplemented still reports `qcc: error: option not implemented yet: <opt>` with exit 2.
- [ ] Usage errors (unknown option, missing option argument, no input, `-`) still print usage on stderr with exit 2.

## Phase 2: Toolchain Invocation

Add the subprocess runner and the two tool steps, with a failure contract that
never leaves a partial artifact behind.

### Tasks

- [ ] Task 2.1: Add `src/toolchain.c` and `include/qcc/toolchain.h` with a private temp directory created by `mkdtemp` under `$TMPDIR` (fallback `/tmp`), a path-join helper, and a `fork` + `execvp` runner that takes an explicit argument vector, never uses a shell, reports a missing tool as a located `qcc: error: cannot run '<tool>': <reason>`, maps a non-zero exit or a signal to a positive status, and removes the temp directory unless `--keep-temps`.
- [ ] Task 2.2: Implement the IL-to-assembly step: write the QBE IL from the emitter to `<tmp>/<basename>.ssa`, run `qbe -t <target> -o <asm> <il>` with the target defaulting to `amd64_sysv`, forward `qbe`'s diagnostics on stderr, propagate its exit status, and leave no artifact when it fails.
- [ ] Task 2.3: Implement the assembly-to-object and assembly-to-executable steps: `-c` runs `cc -c <asm> -o <obj>`, linking runs `cc <asm> -o <exe>`, `-S` stops after `qbe` and copies the assembly to the destination; confirm with `cc` that the produced object links and the produced executable runs.

### Verification

- [ ] `make -B` exits 0 and a hand-built IL file passes `qbe -t amd64_sysv -o <asm>`.
- [ ] `cc -c <asm>` and `cc <asm> -o <exe>` both succeed and the executable runs with the expected exit status.
- [ ] With `qbe` removed from `PATH`, the driver reports the located `cannot run 'qbe'` diagnostic, exits positive and writes no artifact.
- [ ] The temp directory is gone after a successful run and still present with `--keep-temps`.

## Phase 3: End-to-End Wiring and Fixtures

Connect the stages behind the modes and prove the whole path with fixtures.

### Tasks

- [ ] Task 3.1: Wire the pipeline in `src/unit.c` / `src/main.c`: frontend (`unit_compile`, which already runs `semantics_check`) → lowering and SSA → QBE IL emission → toolchain, selected by the mode; keep the AST-dump default and every existing diagnostic contract, and add no process-global state.
- [ ] Task 3.2: Add `tools/run_e2e.py` with fixtures under `tests/e2e/`: compile-and-run fixtures covering the supported subset (integer scalars including `long long` and unsigned, pointers, storage classes, prototyped functions and calls, if/else, while, for, do, switch/case/default, labels and goto, break, continue, return, blocks, expression statements) each compared against a `gcc -std=c99 -O0` build for exit status and stdout; mode checks for `-E`, `--dump-ir`, `-S` and `-c`; reject fixtures asserting a located diagnostic, zero stdout, a positive exit and no artifact; and a toolchain-failure fixture.
- [ ] Task 3.3: Add a `make e2e` target to the root Makefile that builds `qcc` and runs `python3 tools/run_e2e.py`, leaving `make tests` and the other targets unchanged.

### Verification

- [ ] `make -B` and `python3 tools/run_e2e.py` exit 0, and `make tests` stays green.
- [ ] Every supported-subset fixture matches its `gcc -std=c99 -O0` build in exit status and stdout.
- [ ] Every reject fixture produces a located diagnostic, zero stdout, a positive exit and no output artifact.
- [ ] `-E`, `--dump-ir`, `-S` and `-c` outputs are well formed: the `-S` assembly assembles and the `-c` object links.
- [ ] `./qcc test.c` still prints the unchanged AST dump.

## Phase 4: Integration Gate and Handoff

Run the full gate on the reconciled state and record what later work may rely on.

### Tasks

- [ ] Task 4.1: Run and record the full gate: `make -B`, `make tests`, `make e2e`, `./scripts/verify_frontend.sh`, the unchanged `./qcc test.c` AST dump, the separately built `tests/test_hashmap.c`, an ASAN+UBSAN build of `qcc` over the end-to-end corpus, gcc agreement on every fixture, and explicit checks that a frontend rejection and a toolchain failure both leave zero stdout and no artifact.
- [ ] Task 4.2: Document the driver modes, the toolchain requirements (`qbe` and `cc` on `PATH`), the temp-file behavior and `--keep-temps`, and the end-to-end supported subset in `docs/driver.md` with a pointer from `docs/readme.md`; write the handoff note in this track (supported subset, flags, toolchain contract, known gaps: floating point, by-value aggregates, variadics, VLA, inline asm, optimization, register allocation by QBE).

### Verification

- [ ] Every command in the gate is recorded with its exact form and exit code, and all of them exit 0.
- [ ] The ASAN+UBSAN run reports no findings over the end-to-end corpus.
- [ ] The documentation and the handoff note describe the modes, the toolchain contract, the supported subset and the known gaps, and match the landed behavior.

## Final Verification

- [ ] All acceptance criteria met
- [ ] Tests passing (`make -B`, `make tests`, `make e2e`)
- [ ] Documentation updated (`docs/driver.md`, pointer in `docs/readme.md`)
- [ ] Ready for review

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
