# Lexical analysis

The lexer turns a `Source` into preprocessing tokens, then (after
preprocessing) classifies them as C99 tokens and completes literal conversion.

## Main flow

1. `source_create()` owns the file/argv text and path.
2. `lexer_scan_pp()` scans the source into preprocessing tokens:
   identifiers, numbers, character constants, string literals, punctuators,
   newlines and comments/whitespace handling. Each token records its location,
   line/column span, origin `Source` and spelling. Escape sequences in literal
   spellings are validated later, not during scanning.
3. `preprocess_run()` replaces the token array with the expanded preprocessing
   stream (see [preprocessor.md](preprocessor.md)).
4. `lexer_classify()`:
   * calls `include_splice()` so preprocessed header streams are inserted at
     the newline that anchored their `#include`;
   * fills `cclass` (`TOKEN_CLASS_IDENT`, `NUMBER`, `CHAR`, `STRING`, `PUNCT`,
     `NEWLINE`, `OTHER`) and `is_keyword` for every token;
   * calls `literal_convert()` (C99 5.1.1.2 phase 7) to validate literal
     forms and concatenate adjacent string literals into the first token.
     Consumed tokens become `NULL` holes and are removed from the tail of the
     sequence.
5. `parser_run()` consumes the classified stream from the lexer.

The `-E` path stops after preprocessing and `include_splice()` and prints the
token stream via `unit_dump_pp()` without classification.

## Token access

* `lexer_create()` / `lexer_destroy()` manage lexer state.
* `lexer_register()` associates a `Source` with the lexer.
* `lexer_get()`, `lexer_peek()`, `lexer_eat()` and `lexer_advance()` provide
  the parser-facing stream API.
* `lexer_pp_take()` installs the preprocessor's expanded token array.
* `lexer->config` is a borrowed driver configuration pointer used for include
  search paths.

## Include state

The lexer owns include-processing state shared with `include.c`:

* `include_depth` and `include_paths`;
* `pending`, a list of `struct include_pending` records. Each record holds a
  header `Source` used as a marker, an owned array of preprocessed header
  tokens and the next record. `include_splice()` replaces the marker newline
  with the record's tokens followed by the newline, recursively for nested
  includes.

## Literals

The scanner only records literal spellings. Validation, escape decoding,
character values, string/wide-string decoding, adjacent concatenation and
integer/float classification live in [literal.md](literal.md). This keeps the
lexer independent of target type rules and gives the parser, preprocessor
expression evaluator, checker and lowering one implementation to share.
