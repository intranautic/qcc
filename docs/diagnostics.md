# Diagnostics and source rendering

`src/error.c` / `include/qcc/error.h` provide the shared located-diagnostic
helpers used by the lexer, preprocessor, parser, checker and lowering.
`include/qcc/color.h` holds the ANSI color helper used by the renderer.

## Diagnostic helpers

Every helper writes a first line in the standard form:

```
path:line:column: error: message
```

and returns `1` so callers can propagate a positive status. Positions are
1-based.

* `qcc_error_at(path, line, column, fmt, ...)` — explicit path/position.
* `qcc_error_source(source, line, column, fmt, ...)` — uses the source path.
* `qcc_error_token(source, token, fmt, ...)` — uses the token's recorded
  logical line/column, so errors after macro expansion or `#line` still point
  at the use site. `NULL` tokens fall back to `1:1`.
* `qcc_error_eof_position()` / `qcc_error_eof()` — report end-of-file
  positions.
* `source_error(source, line, column, fmt, ...)` — legacy entry point used by
  older callers. Its line is physical; active `#line` mapping is applied and
  the diagnostic goes through the same central rendering path.

## Source-context rendering

Rendering is opt-in through `qcc_error_render(bool enable)` (default off).
When enabled, the first diagnostic line is unchanged and is followed by the
offending source line and a caret under the reported column (or underlined
over the token span when a length is known). Rendering maps logical lines
back to physical source lines for `#line`/macro-adjusted tokens. If a position
cannot be rendered, output degrades to the unchanged single line.

Color modes (`QccErrorColor`):

| Mode | Behavior |
| --- | --- |
| `QCC_ERROR_COLOR_AUTO` | Color only on a terminal; `NO_COLOR` disables it and `TERM=dumb` has no escapes |
| `QCC_ERROR_COLOR_ALWAYS` | Color whenever rendering is enabled |
| `QCC_ERROR_COLOR_NEVER` | Never emit escape sequences |

Use `qcc_error_set_color_mode()` / `qcc_error_color_mode()` to configure it.

## Diagnostic notes

`qcc_error_note_at()`, `qcc_error_note_source()` and `qcc_error_note_token()`
emit a secondary line in the same path/position form with `note:` instead of
`error:`:

```
path:line:column: note: previous declaration of 'x' was here
```

Notes follow token `#line`/origin rules but never emit source context and do
not change an exit status. The semantic checker uses them to point back to an
earlier declaration, case value, default label or label definition.

## Friendly parser and checker messages

* Parser expected-token diagnostics name the token that was found, for
  example `expected ';' before '}' token`, or `before end of input` at EOF.
* An unclosed `{` at end of input (block, aggregate, enum or initializer)
  adds a note at the unmatched opener (`to match this '{' here`); a missing
  `)` after a complete-looking `void` parameter likewise reports
  `expected ')' before '<token>' token` rather than an unsupported-type error.
* Undeclared identifiers and missing struct/union members suggest the nearest
  visible name when one is within a small edit distance. Matching ignores
  case and treats an adjacent transposition as one edit.
* Function-call arity diagnostics name the callee and show the expected and
  actual argument counts; argument-type diagnostics include the argument
  index and callee name. Type errors also describe non-callable objects and
  append the target variable name for assignment mismatches.
* Redeclaration/redefinition/conflicting-type errors add a note at the prior
  declaration; duplicate `case` values, `default` labels and labels add a
  note at the earlier occurrence.

## Driver options

The driver applies diagnostics options before the generic GCC fallback so they
stay on the native compiler:

* `-fdiagnostics-show-caret` / `-fno-diagnostics-show-caret` — enable or
  disable source line/caret rendering (default: enabled).
* `-fdiagnostics-color[=auto|always|never]` — choose color mode (default:
  auto).
* `-fno-diagnostics-color`, `-fcolor-diagnostics`,
  `-fno-color-diagnostics` — convenience aliases for never/always modes.

`config.c` stores these settings (`diagnostics_show_caret`,
`diagnostics_color`); `main.c` installs them into `error.c` before compiling.
