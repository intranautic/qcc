#ifndef UNIT_H_
#define UNIT_H_

#include "qcc/config.h"

#include "qcc/symbol.h"
#include "qcc/source.h"
#include "qcc/lexer.h"
#include "qcc/ast.h"
#include "qcc/parser.h"

typedef struct unit Unit;
struct unit {
  Config config;
  const char* file;
  /* the unit owns its source and keeps it alive until every borrower, the
     classified token stream and the tree, has been destroyed */
  Source* source;
  Symtab* table;
  Lexer* lexer;
  Parser* parser;
  /* owned by the parser registry, NULL until a run succeeds */
  Node* tree;
};

/* translation unit constructor/destructor methods */
Unit* unit_create(void);
void unit_destroy(Unit* unit);
/* register a file as source of translation unit, -1 when it cannot be read */
int unit_register(Unit* unit, const char* file);
/*
 * Compile a single translation unit: scan, preprocess, classify and parse.
 * Returns 0 on success, when `unit->tree` holds the translation unit, and a
 * positive status after a located diagnostic on stderr.  Nothing is dumped.
 */
int unit_compile(Unit* unit);
#endif // UNIT_H_
