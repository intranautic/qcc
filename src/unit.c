#include <stdlib.h>

#include "qcc/unit.h"
#include "qcc/logger.h"
#include "qcc/preprocess.h"

Unit* unit_create(void) {
  Unit* unit = (Unit*)calloc(1, sizeof(Unit));

  if (!unit)
    return NULL;

  unit->lexer = lexer_create();
  unit->table = symtab_create();
  unit->parser = parser_create(unit->lexer, unit->table);

  if (!unit->lexer || !unit->table || !unit->parser) {
    unit_destroy(unit);
    return NULL;
  }
  return unit;
}

void unit_destroy(Unit* unit) {
  if (!unit)
    return;

  /* the parser registry frees every node, including a partial tree */
  parser_destroy(unit->parser);
  /* the lexer frees the classified token stream borrowed by those nodes */
  lexer_destroy(unit->lexer);
  /* the source outlives every borrower */
  source_destroy(unit->source);
  symtab_destroy(unit->table);
  free(unit);
  return;
}

int unit_register(Unit* unit, const char* file) {
  if (!unit || !file)
    return -1;

  unit->file = file;
  unit->source = source_create(file);
  if (!unit->source)
    return -1;
  return 0;
}

int unit_compile(Unit* unit) {
  int status;

  if (!unit || !unit->lexer || !unit->parser || !unit->source)
    return 1;

  /* a new run releases the nodes of the previous one */
  unit->tree = NULL;

  status = lexer_scan_pp(unit->lexer, unit->source);
  if (status != 0)
    return status > 0 ? status : 1;

  status = preprocess_run(unit->lexer);
  if (status != 0)
    return status > 0 ? status : 1;

  status = lexer_classify(unit->lexer);
  if (status != 0)
    return status > 0 ? status : 1;

  unit->tree = parser_run(unit->parser);
  if (!unit->tree)
    return 1;

  return 0;
}
