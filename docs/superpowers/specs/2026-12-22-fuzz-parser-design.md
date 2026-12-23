# Grammar-Driven Parser Fuzz Testing for qcc

## Intent

Add a comprehensive fuzz-oriented test suite for qcc's existing parser and
frontend without replacing or modifying the parser. The suite must be
deterministic by default, run from a new `make fuzz` target, and give useful
failure reproduction details.

## Goals

- Provide a seedable, grammar-driven C source generator in Python.
- Exercise valid C constructs through compile-and-run differential testing
  against GCC.
- Exercise malformed inputs against qcc's parser and require clean rejection
  without crashes, hangs, sanitizer reports, or leftover outputs.
- Cover the compiler's main frontend/parser surface: expressions, literals,
  declarations, control flow, arrays, records, pointers, functions, globals,
  preprocessing, and type conversions.
- Run a bounded deterministic set of cases by default for CI use.

## Non-goals

- Replacing or regenerating qcc's parser.
- Adding a new parser-generator dependency or requiring clang libFuzzer.
- Exhaustive proof of C conformance.
- Requiring valid generated programs to exercise unsupported future C features.

## Design

- `tools/fuzz_generator.py` owns deterministic generation:
  - A seeded `ProgramGenerator` produces valid, defined-behavior C programs
    from a recursive grammar over expressions, statements, declarations,
    functions, records, arrays, pointers, literals, and preprocessing.
  - A mutation path derives malformed source from generated valid programs,
    plus grammar-based malformed fragments for deterministic rejection tests.
  - Every valid program prints deterministic values and exits zero.
- `tools/run_fuzz.py` owns execution and oracles:
  - Default seed and iteration count come from `FUZZ_SEED` and
    `FUZZ_ITERATIONS`; CLI options provide explicit control.
  - Each valid case compiles and runs with both qcc and GCC; exit status and
    stdout must match.
  - Each malformed case runs `qcc -fsyntax-only` (or equivalent parser pass);
    qcc must terminate within the timeout, not die from a signal, and must not
    emit sanitizer markers. Acceptable rejection diagnostics may vary.
  - Failures report seed, case number, category, and source; a `--replay`
    option reproduces a specific case.
- `Makefile` adds a `fuzz` target depending on `qcc` and invokes the runner
  with `QCC_BUILD_DIR`.
- `docs/testing.md` documents `make fuzz`, environment controls, and the
  generated valid/invalid scope.

## Testing Strategy

- Generator tests validate determinism (same seed produces identical source),
  valid-case grammar coverage, and that malformed cases are rejected.
- Runner tests validate commands and oracles using temporary files.
- `make fuzz` is the integration check; existing `make check-all` must remain
  unchanged and passing.
