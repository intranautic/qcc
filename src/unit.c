#include <stdlib.h>

#include "qcc/unit.h"
#include "qcc/logger.h"
#include "qcc/preprocess.h"
#include "qcc/semantics.h"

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

  /* one profile for the whole unit: the predicate types are sized from it */
  unit->target = target_x86_64_linux();
  type_bind_target(unit->target);

  return unit;
}

int unit_own_type(Unit* unit, Type* type) {
  if (!unit || !type)
    return -1;

  if (unit->owned_count == unit->owned_capacity) {
    size_t capacity = unit->owned_capacity ? unit->owned_capacity * 2 : 16;
    Type** types = (Type**)realloc(unit->owned_types, capacity * sizeof(Type*));
    if (!types)
      return -1;
    unit->owned_types = types;
    unit->owned_capacity = capacity;
  }

  unit->owned_types[unit->owned_count++] = type;
  return 0;
}

void unit_destroy(Unit* unit) {
  size_t i;

  if (!unit)
    return;

  /* the parser registry frees every node, including a partial tree */
  parser_destroy(unit->parser);
  /* symbols are freed before the token stream their names are borrowed from */
  symtab_destroy(unit->table);
  /* types the checker constructed are freed after every borrower */
  for (i = 0; i < unit->owned_count; i++)
    type_free(unit->owned_types[i]);
  free(unit->owned_types);
  /* the lexer frees the classified token stream borrowed by those nodes */
  lexer_destroy(unit->lexer);
  /* the source outlives every borrower */
  source_destroy(unit->source);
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

  /* declarations and expressions are checked against the target profile
     before the unit may be reported as successfully compiled */
  status = semantics_check(unit);
  if (status != 0)
    return status > 0 ? status : 1;

  return 0;
}
