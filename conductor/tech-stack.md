# Tech Stack

## Languages

| Language | Version | Scope |
| -------- | ------- | ----- |
| C99 | gcc 16.2.1 | The compiler itself: `src/`, `include/qcc/`, `tests/` |
| Python | 3.14 | Test harness only: `tools/run_tests.py` |

## Build

- GNU Make 4.4.1; `CC = gcc`.
- `CFLAGS = -D_DEFAULT_SOURCE $(DEBUG) -std=c99 -I include -g`.
- Targets: `all`, `clean`, `debug`, `tests`, `format`.
- The Makefile tracks neither headers nor build flags. Run `make -B` after any
  header or build-flag change; plain `make` can reuse stale objects.
- `make clean` (also run by `make debug`) deletes all `*.o` and `*~` files
  recursively.

## Backend

- QBE, installed at `/usr/bin/qbe`.
- Targets: `amd64_sysv` (default), `amd64_apple`, `amd64_win`, `arm64`,
  `arm64_apple`, `rv64`.
- qcc emits QBE IL; QBE performs instruction selection, register allocation
  and assembly emission.

## Tests

- `make tests` runs `tools/run_tests.py`, which drives `qcc`
  (`Frontend.test_file`, `Frontend.test_smoke`) and the `build/pp_dump` probe
  (`Frontend.test_lex`, `Frontend.test_macro`).
- `tests/test_hashmap.c` is built separately:
  `gcc -D_DEFAULT_SOURCE -std=c99 -Iinclude tests/test_hashmap.c src/hashmap.c src/list.c -o build/test_hashmap`.
  Keep assertions enabled: some operations run inside `assert`.

## Not Used

- No frontend framework (CLI only).
- No database.
- No web backend.
- No lint or format configuration files exist in the repo.

## Environment

Built and run locally on Linux x86-64 (kernel 7.3.8, CachyOS).

## Repository Layout

- `src/` — implementation: lexer, preprocessor, parser, semantics, type,
  symbol, AST, plus empty stubs for `cfg.c`, `codegen.c`, `dataflow.c`,
  `optimize.c`, `ssa.c`, `llir.c`.
- `include/qcc/` — public headers.
- `tests/` — C test sources.
- `tools/` — `run_tests.py`.
- `scripts/` — `build.sh`, `install.sh`, `verify_frontend.sh`.
- `docs/` — `n1256.pdf`, `preprocessor.md`, `readme.md`, `symbol.md`,
  `target.md`, `todo.md`, `superpowers/`.
