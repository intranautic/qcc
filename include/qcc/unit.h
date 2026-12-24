#ifndef UNIT_H_
#define UNIT_H_

#include <stddef.h>

#include "qcc/config.h"

#include "qcc/ast.h"
#include "qcc/lexer.h"
#include "qcc/llir.h"
#include "qcc/parser.h"
#include "qcc/source.h"
#include "qcc/symbol.h"
#include "qcc/target.h"

typedef struct unit Unit;
struct unit {
  Config config;
  const char *file;
  /* the unit owns its source and keeps it alive until every borrower, the
     classified token stream and the tree, has been destroyed */
  Source *source;
  Symtab *table;
  Lexer *lexer;
  Parser *parser;
  /* owned by the parser registry, NULL until a run succeeds */
  Node *tree;
  /* the profile every type property of this unit is read from */
  const Target *target;
  /* types constructed while checking, owned by the unit */
  Type **owned_types;
  size_t owned_count;
  size_t owned_capacity;
  /* lowered IR, owned by the unit once unit_lower succeeds */
  IrModule *ir;
};

/* translation unit constructor/destructor methods */
Unit *unit_create(void);
void unit_destroy(Unit *unit);
/* copy driver settings (include paths, modes) into a unit */
void unit_set_config(Unit *unit, const Config *config);
/* register a file as source of translation unit, -1 when it cannot be read */
int unit_register(Unit *unit, const char *file);
/* hand a constructed type over to the unit, 0 on success */
int unit_own_type(Unit *unit, Type *type);
/*
 * Compile a single translation unit: scan, preprocess, classify and parse.
 * Returns 0 on success, when `unit->tree` holds the translation unit, and a
 * positive status after a located diagnostic on stderr.  Nothing is dumped.
 */
int unit_compile(Unit *unit);
/* run only the scan/preprocess phases for -E; pp_tokens stay in lexer */
int unit_preprocess(Unit *unit);
/* write the preprocessed token stream (one line per source newline) to out */
int unit_dump_pp(Unit *unit, FILE *out);
/*
 * Lower the checked tree to IR, build its CFG and construct SSA.  Returns 0
 * when unit->ir holds the result, a positive status after a located
 * diagnostic, and leaves unit->ir NULL after any failure.
 */
int unit_lower(Unit *unit);
#endif // UNIT_H_
