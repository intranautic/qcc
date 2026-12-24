#ifndef PARSER_H_
#define PARSER_H_

#include <stddef.h>

#include "qcc/lexer.h"
#include "qcc/source.h"
#include "qcc/token.h"

#include "qcc/ast.h"
#include "qcc/type.h"

#include "qcc/symbol.h"

typedef struct parser Parser;
struct parser {
  /* non owning reference to the lexer, DO NOT DEALLOCATE! */
  Lexer *lexer;
  /* non owning reference to symbol table, DO NOT DEALLOCATE! */
  Symtab *tabref;
  /* reference to current local function being parsed */
  Symbol *local;
  /* cursor into lexer->pp_tokens, newline tokens are skipped */
  size_t index;
  /* nonzero once a located diagnostic has been reported for this run */
  int failed;
  /*
   * Flat registry of every node allocated by this parser.  A node is appended
   * exactly once, at allocation, so a partially built tree is released
   * completely and without double frees by `parser_destroy`.
   */
  Node **nodes;
  size_t node_count;
  size_t node_capacity;
};

/* constructor/destructor methods for parser state */
Parser *parser_create(Lexer *lexer, Symtab *tabref);
void parser_destroy(Parser *parser);

/*
 * Parse the classified preprocessing token sequence currently held by the
 * lexer (C99 6.9) and return the `NODE_TRANSLATION_UNIT` that owns the
 * ordered list of external declarations.
 *
 * Returns NULL after a located diagnostic on stderr; every node built so far
 * stays registered for cleanup.  A previous run's nodes are released on entry,
 * so a caller must drop any tree it kept from an earlier run.
 */
Node *parser_run(Parser *parser);
#endif // PARSER_H_
