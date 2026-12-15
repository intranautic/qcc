# Specification: End-to-End Compile Pipeline

**Track ID:** e2e-pipeline_20261214
**Type:** Feature
**Created:** 2026-12-14
**Status:** Draft

## Summary

Connect the existing frontend, the IR lowering and SSA work, the QBE IL emitter
and the driver into one pipeline, so that `qcc` turns a C source file into a
runnable program: frontend → checked AST → IR in SSA form → QBE IL → `qbe` →
`cc`. Today `qcc` stops after checking and prints an AST dump.

## Context

Verified state on `frontend-slice` (HEAD `596f7df`):

- `src/main.c` (72 lines) already drives compilation from
  `config_parse(argc, argv)` and handles `CONFIG_HELP`, `CONFIG_VERSION`,
  `CONFIG_USAGE_ERROR`, `CONFIG_UNIMPLEMENTED`
  (`qcc: error: option not implemented yet: %s` on stderr, exit 2) and
  `CONFIG_OK` (loops over `config->inputs`, stops at the first failing input).
  `compile_file` runs `unit_compile` and calls `ast_dump(unit->tree, 0)` on
  success. There is no output-file, mode or toolchain handling.
- `include/qcc/unit.h` embeds `Config config` in `struct unit` next to `file`,
  `source`, `table`, `lexer`, `parser`, `tree`, `target` and `owned_types`.
  `unit_compile` is documented as "scan, preprocess, classify and parse",
  returning 0 with `unit->tree` set and a positive status after a located
  diagnostic, and "Nothing is dumped".
- `src/unit.c` `unit_compile` (line 80) runs `lexer_scan_pp` (89),
  `preprocess_run` (93), `lexer_classify` (97),
  `unit->tree = parser_run(unit->parser)` (101) and `semantics_check(unit)`
  (107). Nothing after checking exists yet.
- No subprocess or temp-file helper exists anywhere in `src/` or `include/`
  (no `fork`, `execvp`, `system`, `mkstemp`, `mkdtemp`, `popen`).
- `src/codegen.c` is still 0 lines while `include/qcc/codegen.h` is 193 lines:
  the QBE IL emitter track is in flight. The driver track has landed
  `66ccfef` "drive compilation from the parsed Config" and `78899d3` "handle
  help, version and unimplemented options" (`src/config.c` 143 lines,
  `include/qcc/config.h` 62 lines). The diagnostics track has landed
  `596f7df` "opt-in source-line and caret rendering".
- Tools on this machine: `/usr/bin/qbe` (`qbe [OPTIONS] {file.ssa, -}`,
  `-o file`, `-t <target>` among `amd64_sysv` (default), `amd64_apple`,
  `amd64_win`, `arm64`, `arm64_apple`, `rv64`, `-d <flags>`), plus
  `/usr/bin/cc`, `/usr/bin/gcc`, `/usr/bin/as` and `/usr/bin/ld`.
- Root Makefile targets are `all`, `clean`, `debug`, `tests` and `format`; there
  is no `e2e` target. `tests/` holds `Makefile`, `README.md`, `pp_dump.c`,
  `test_ast.c`, `test_config.c`, `test_hashmap.c`, `test_lexer.c`,
  `test_logger.c`, `test_parser.c`, `test_source.c`, `test_symbol.c` and
  `test_token.c`.
- The workflow smoke test requires `./qcc test.c` to print the AST dump, and
  `ir-ssa_20261214` requires the default no-flag AST dump to stay byte-for-byte
  unchanged. This track therefore keeps the AST dump as the no-flag default and
  puts every compilation mode behind an explicit option.

## User Story

As a compiler developer, I want `qcc` to compile a C program end to end through
the driver so that I can run the result and compare it against gcc instead of
reading an AST dump.

## Acceptance Criteria

- [ ] The prerequisite tracks are complete and green, and their commit hashes and evidence are recorded in this track.
- [ ] `./qcc prog.c -o prog` produces a runnable executable for the supported subset, and the program's exit status and stdout match a `gcc -std=c99 -O0` build of the same source.
- [ ] With no mode flag and no `-o`, `qcc` still prints the byte-identical AST dump it prints today.
- [ ] `-S`, `-c`, `-E` and `--dump-ir` produce assembly, an object, the preprocessed token stream and the IR respectively; `-S` output assembles and `-c` objects link with `cc`.
- [ ] `-o FILE`, `-S`, `-c`, `-E`, `-I DIR`, `--dump-ir` and `--keep-temps` parse as specified, while `--help`/`-h`, `--version`, `--`, the usage errors (exit 2) and stop-at-first-failing-input behavior are unchanged; options that remain unimplemented still report `option not implemented yet`.
- [ ] Toolchain invocation uses `fork` + `execvp` with an explicit argument vector and never a shell; a missing `qbe` or `cc` is a located `qcc: error: cannot run '<tool>': <reason>` with a positive exit status.
- [ ] Every failure path (frontend rejection, lowering rejection, `qbe` failure, `cc` failure) leaves zero stdout, a located diagnostic on stderr, a positive exit status and no partial output artifact.
- [ ] Intermediate files live in a private `mkdtemp` directory under `$TMPDIR` (fallback `/tmp`) that is removed on success and kept only with `--keep-temps`.
- [ ] `tools/run_e2e.py`, wired to a new `make e2e` target, covers the supported subset, all four modes, the reject fixtures and the toolchain-failure fixture, and passes; `make tests` and the existing suite stay green.
- [ ] An ASAN+UBSAN build of `qcc` runs the end-to-end corpus clean.
- [ ] Documentation records the modes, the toolchain contract, the supported subset and the known gaps, and a handoff note is written in this track.

## Dependencies

- `driver-options_20261214` — `Config`, `config_parse`, `config_usage`, the
  `CONFIG_*` status set and `src/main.c` argument handling. This track extends
  them; it does not rebuild them.
- `ir-ssa_20261214` — AST-to-IR lowering, CFG, SSA construction and the
  `--dump-ir` dump. Currently held at its Phase 0 gate.
- `qbe-emit_20261214` — the in-memory QBE IL builder and textual emitter in
  `include/qcc/codegen.h` / `src/codegen.c`.
- Transitively `declarator-raise_20261214` (the gate `ir-ssa_20261214` waits
  for) and `pp-gaps_20261214` for `-I` search-path behavior: this track only
  threads the parsed `-I` list into the preprocessor and must not duplicate the
  resolution logic.
- `arrays-typedef_20261214` and `aggregates-enums_20261214` only widen the
  subset that can reach the backend; this track must not hard-code a stale
  reject list.

## Out of Scope

- IR lowering, CFG and SSA internals (`ir-ssa_20261214`).
- The QBE IL builder and printer internals (`qbe-emit_20261214`).
- Option-parsing infrastructure (`driver-options_20261214`).
- Include search-path resolution (`pp-gaps_20261214`).
- Optimization passes, register allocation (QBE's job), writing object files or
  linking in-process (delegated to `cc`), and any in-process assembler.
- Floating point, by-value aggregates, variadics, VLA, inline asm, `_Pragma`
  semantics and parsing real system headers.
- Changing the no-flag AST dump, the legacy `src/x86_backend.c` /
  `src/x86_regalloc.c` stubs, and any fuzzing harness.

## Technical Notes

- Mode table: no mode flag and no `-o` → AST dump on stdout (unchanged);
  `-o FILE` → link an executable at `FILE`; `-S` → assembly (`-o` or
  `<basename>.s`); `-c` → object (`-o` or `<basename>.o`); `-E` → preprocessed
  tokens on stdout (or `-o`); `--dump-ir` → IR on stdout (or `-o`);
  `--keep-temps` → keep the intermediate IL, assembly and object files.
- Toolchain contract: write the IL to `<tmp>/<basename>.ssa`, run
  `qbe -t <target> -o <asm> <il>` with the target defaulting to `amd64_sysv`,
  then `cc -c <asm> -o <obj>` for `-c` and `cc <asm> -o <exe>` for linking.
  `-S` stops after `qbe`.
- The runner lives in a new `src/toolchain.c` / `include/qcc/toolchain.h`
  (no existing module owns subprocess work and `src/main.c` / `src/config.c`
  stay small). It uses `fork` + `execvp`, never `system`, propagates a non-zero
  exit or signal as a positive status, and reports a missing tool with a
  located `qcc: error: cannot run '<tool>': <reason>`.
- Failure contract: zero stdout, one located `path:line:column: error:` or
  `qcc: error:` line on stderr, positive exit status, and no output artifact
  left behind.
- No new process-global state; the mode and the toolchain settings live on the
  existing `Config`.
- Oracle: `gcc -std=c99 -O0` for run comparison, and
  `gcc -std=c99 -pedantic-errors -fsyntax-only` for reject agreement.
- Constraints: C99 with `_DEFAULT_SOURCE`, minimal diffs, `make -B` after any
  header or flag change, tasks run sequentially because they share
  `src/main.c`, `src/config.c`, `src/unit.c` and `tools/`, one Conventional
  Commit per task, and no fuzzing harness.

---

_Generated by Conductor. Review and edit as needed._
