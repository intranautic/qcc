# Local literal conversion and constant evaluation

`src/literal.c` / `include/qcc/literal.h` centralize all C literal and scalar
constant work that was previously spread across the lexer, preprocessor
evaluator, parser, checker, optimizer and lowering. Replacing `charlit.c`,
this module knows literal spellings and typed scalar folding; callers supply
lookup callbacks through the `ConstResolver` seam.

## Literal validation and concatenation

`literal_convert(Token **toks, size_t count, Source *source)` runs inside
`lexer_classify()` after macro expansion (C99 5.1.1.2 phase 7):

* inspects character/string literal spellings for unsupported forms;
* diagnoses malformed escapes and universal character names outside the
  supported wide-string case;
* concatenates adjacent `TOKEN_PP_STRING` tokens into the first token,
  preserving location/origin rules and dropping absorbed tokens.

The parser therefore sees one string token where the scanner produced several.

## Decoding

### Character constants

`literal_decode_char(spelling, &out)` evaluates narrow and `L` wide character
constants, including multi-character constants and octal/hex/universal
escapes. Status codes:

| Code | Meaning |
| --- | --- |
| `LITERAL_OK` | value produced |
| `LITERAL_ERR_EMPTY` | empty spelling (`''`) |
| `LITERAL_ERR_UNTERMINATED` | missing closing quote |
| `LITERAL_ERR_ESCAPE` | invalid escape sequence |
| `LITERAL_ERR_INVALID` | malformed literal |

### String literals

`literal_decode_string(spelling, &DecodedString)` produces a NUL-terminated
buffer with:

* `data` — owned decoded bytes (wide strings use 4-byte units);
* `bytes` — byte length of the decoded content;
* `units` — code-unit count (bytes for narrow, wide characters for `L`);
* `wide` — nonzero for wide strings.

Free it with `literal_decoded_string_free()`. Universal character names are
supported in wide string literals; unsupported forms return
`LITERAL_ERR_INVALID`.

### Integer spellings

`literal_parse_int(spelling, &LiteralIntInfo)` parses decimal, octal and hex
integer constants and validates suffix order/case (including `u`, `l`, `ll`,
`ul`, `ull`, etc.). `LiteralIntInfo` records `value`, `decimal`, `longs`
(0/1/2) and `unsigned_suffix`. Statuses are:

* `LITERAL_INT_OK`;
* `LITERAL_INT_TOO_LARGE` (overflow beyond 64 bits);
* `LITERAL_INT_FLOAT` (the spelling is a floating constant);
* `LITERAL_INT_INVALID` (malformed digits/suffix).

`literal_parse_int_value()` combines character and integer spellings for
callers that need an immediate `int64_t`.

### Floating spellings

* `literal_classify_float_spelling(spelling, &is_float, &is_long)` returns
  `1` for a floating constant, `0` for an integer, `-1` for malformed input
  and reports the `f`/`F` and `l`/`L` suffix flags.
* `literal_parse_float(spelling, &double)` validates and converts a float
  spelling.

## Constant evaluation

`const_eval_value()`, `const_eval_int()` and `const_eval_double()` fold AST
constant expressions into `ConstValue { is_float, i, d, type }`. They return
nonzero on success; on failure `bad` optionally receives the node that
rejected the expression.

`ConstResolver` provides optional callbacks used when the node does not
already carry the answer:

* `ident(ctx, node, &value)` — resolve identifiers such as parser-local enum
  constants;
* `sizeof_type(ctx, node)` — infer a type for `sizeof(expr)` during parsing.

Flags select the evaluation dialect:

| Flag | Effect |
| --- | --- |
| `CONST_ALLOW_CASTS` | fold explicit casts and their conversions |
| `CONST_ALLOW_COMMA` | allow the comma operator (otherwise rejected) |
| `CONST_LC_SHORT` | short-circuit `&&`/`||` (parser/low-level stage needs this) |
| `CONST_TERNARY_SHORT` | evaluate only the selected ternary arm |
| `CONST_STRICT_SHIFTS` | reject out-of-width/negative shifts and signed overflow shifts (constant-expression checking) |
| `CONST_ALLOW_FLOAT` | permit floating constants and conversions |

`const_eval_double()` always enables `CONST_ALLOW_FLOAT`.

The evaluator understands integer and character constants, enum identifiers,
`sizeof`, casts, unary operators, arithmetic/bitwise/comparison/logical/
comma operators, shifts and ternaries. It normalizes results to declared type
width and signedness, folds floating operations with float rounding where
applicable, rejects division/modulo by zero, and masks shifts when not in
strict mode. When a node carries a semantics annotation, the evaluator applies
the node's conversion trailer (`SEM_CONV_VALUE` / `SEM_CONV_TRUTH`) before
returning, so checked trees and parser-time trees fold with the same
conventions.

## Consumers

* **Lexer** — `literal_convert()` for validation/concatenation.
* **Preprocessor** — `literal_parse_int()` and `literal_decode_char()` in
  `ppexpr.c` for `#if` expressions.
* **Parser** — `const_eval_int()` with a resolver for array bounds, enum
  values, bitfield widths and similar parser-time constants;
  `literal_decode_string()` for string initializer array lengths.
* **Semantics** — `literal_parse_int()`, `literal_decode_char()`,
  `literal_classify_float_spelling()` for typing literals; `const_eval_int()`
  with `CONST_STRICT_SHIFTS` for C constant-expression validation.
* **Lowering** — `literal_decode_string()` for string/wide-string data;
  `const_eval_int()`/`const_eval_double()` for static initializers and array
  bounds, using permissive folding flags where the frontend already validated
  the expression.
