# Syntax parsing

`src/parser.c` is a hand-written recursive-descent parser over the classified
preprocessing-token stream produced by `lexer_classify()`. It produces the AST
defined in `include/qcc/ast.h`.

## Entry points and ownership

```c
Parser *parser_create(Lexer *lexer, Symtab *tabref);
void    parser_destroy(Parser *parser);
Node   *parser_run(Parser *parser);
```

A `Parser` borrows the lexer and symbol table. Every allocated `Node` is
registered in the parser's node registry, including partial trees, and is
freed by `parser_destroy()`. `parser_run()` returns the
`NODE_TRANSLATION_UNIT` root or `NULL` after a located syntax diagnostic.

## Grammar coverage

The parser handles:

* declaration specifiers, storage classes, qualifiers and GNU attributes;
* declarators and abstract declarators, including nested pointer/array/
  function declarators, parameter lists and variadic parameters;
* structs, unions, enums, typedef names and scoped symbol registration in the
  parser's symbol table;
* initializers, including nested brace lists and designators;
* statements: compound blocks, declarations mixed with statements, `if`,
  `while`, `do`, `for`, `switch`/`case`/`default`, labels, `goto`, `break`,
  `continue`, `return`, expression statements and GNU `asm` statements
  (including extended GCC/Clang templates, operands, constraints and
  clobbers);
* full C expression precedence including casts, `sizeof`, compound literals,
  comma, assignment/compound assignment and ternary expressions.

Syntax errors use `parser_fail()` with source locations and
`parser_sync()` to recover far enough to report one diagnostic per parse.
Expected-token messages append the found token spelling (`before ';' token`)
or `before end of input`; EOF expectations therefore pass a `NULL` token so
the diagnostic points at end-of-file rather than the preceding token.

## Parser-time constant evaluation

Some declarations need constants before full type checking:

* array bounds and unspecified array lengths;
* enumerator values;
* bitfield widths;
* `sizeof`/`_Alignof`-like constant contexts.

The parser delegates folding to `literal.c` instead of keeping its own
evaluator. `parser_eval_const()` supplies a `ConstResolver` with:

* `parser_const_ident` — looks up parser-visible enum constants in the
  current scope;
* `parser_const_sizeof_type` — infers the type of a `sizeof` expression from
  the provisional AST.

It calls `const_eval_int()` with `CONST_ALLOW_CASTS | CONST_TERNARY_SHORT`.
`parser_string_init_count()` and `parser_infer_array_length()` use
`literal_decode_string()` to size character/wide-character array initializers
from decoded code units rather than raw spelling length.

The parser's types are provisional; `semantics_check()` later adopts/replaces
types, records resolved sizes/alignments/linkage and validates the whole tree.
