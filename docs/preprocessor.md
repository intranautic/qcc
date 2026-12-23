# Preprocessor

Preprocessing operates on the preprocessing-token stream produced by the
lexer. It runs before C token classification and parsing, and expansion is
performed in place on the token sequence; directives and the lexer state are
deliberately coupled because directives such as `#include` change lexer
state.

## Pipeline

`unit_compile()` and `unit_preprocess()` call `preprocess_run()`:

1. `apply_cli_directives()` applies `-D`/`-U` definitions and command-line
   macro state in command-line order.
2. `process_forced_includes()` handles `-include` and `-imacros`.
3. The token stream is walked line by line:
   * lines whose first token is `#` or `%:` at line start go to
     `directive_handle()`;
   * lines in inactive conditional groups are dropped except for their
     newlines;
   * ordinary lines are expanded with `expand_range()`.
4. `conditional_finish()` reports unterminated conditional groups.
5. The expanded token array is installed back into the lexer with
   `lexer_pp_take()`.

During `#include`, `include_process()` opens the winning header, recursively
preprocesses it and queues a pending header stream. The enclosing stream keeps
only the newline of the directive line, marked with the header `Source`.
`include_splice()` (called from `lexer_classify()` and from
`unit_preprocess()`) replaces that marker with the header tokens followed by
the newline, repeating until nested includes are resolved. `-E` prints this
result with `unit_dump_pp()`.

## Modules

* `preprocess.c` — top-level preprocessing driver, command-line macro
  directives and forced includes.
* `directive.c` — directive handling: `#define`, `#undef`, `#include`,
  `#error`, `#line`, conditionals (`#if`, `#ifdef`, `#ifndef`, `#elif`,
  `#elifdef`/`#elifndef` where accepted, `#else`, `#endif`), `#pragma`
  (accepted and ignored), null directives, conditional active state and
  predefined macro names.
* `expand.c` — macro expansion: object-like and function-like invocation,
  argument collection, parameter substitution, stringizing `#`, token pasting
  `##`, rescanning, hide sets to prevent recursive expansion, predefined
  macros and expansion depth limits.
* `macro.c` — owned macro definitions and the macro table (`MacroTable`),
  lookup/insert/remove, deep token clones, object/function macro constructors.
* `include.c` — header search order, source opening, include depth limit,
  recursive preprocessing and pending-header splicing with origin-based
  anchoring.
* `ppexpr.c` — `#if`/`#elif` controlling-expression evaluator. Integer and
  character constants are delegated to `literal.c`, so integer spellings,
  suffixes, overflow diagnostics and character escapes agree with the rest of
  the compiler.

## Header search

Header lookup follows GCC order:

1. For quoted includes, the including file's directory; then `-iquote`.
2. `-I`.
3. `-isystem`.
4. Standard system directories (unless `-nostdinc`).
5. `-idirafter`.

`stdatomic.h` has a built-in fallback header when the normal search fails.
Missing headers produce a located `cannot find include file` or include-error
diagnostic.

## Diagnostics

Errors are reported through `pp_located_error()` with the offending token's
source location. Unsupported directives and malformed macro definitions fail
with a positive status; the caller stops and reports the located diagnostic
without producing an AST or output file.
