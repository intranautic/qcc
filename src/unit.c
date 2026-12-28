#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/cfg.h"
#include "qcc/logger.h"
#include "qcc/lower.h"
#include "qcc/optimize.h"
#include "qcc/preprocess.h"
#include "qcc/semantics.h"
#include "qcc/ssa.h"
#include "qcc/unit.h"

Unit *unit_create(void) {
  Unit *unit = (Unit *)calloc(1, sizeof(Unit));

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

void unit_set_config(Unit *unit, const Config *config) {
  if (!unit || !config)
    return;
  unit->config = *config;
  if (unit->lexer)
    unit->lexer->config = &unit->config;
  if (config_windows_target(config)) {
    unit->target = target_x86_64_windows();
    type_bind_target(unit->target);
  }
}

int unit_own_type(Unit *unit, Type *type) {
  if (!unit || !type)
    return -1;
  if (type->owned)
    return 0;

  if (unit->owned_count == unit->owned_capacity) {
    size_t capacity = unit->owned_capacity ? unit->owned_capacity * 2 : 16;
    Type **types =
        (Type **)realloc(unit->owned_types, capacity * sizeof(Type *));
    if (!types)
      return -1;
    unit->owned_types = types;
    unit->owned_capacity = capacity;
  }

  unit->owned_types[unit->owned_count++] = type;
  type->owned = true;
  return 0;
}

void unit_destroy(Unit *unit) {
  size_t i;

  if (!unit)
    return;

  ir_module_destroy(unit->ir);
  unit->ir = NULL;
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

int unit_register(Unit *unit, const char *file) {
  if (!unit || !file)
    return -1;

  unit->file = file;
  unit->source = source_create(file);
  if (!unit->source)
    return -1;
  return 0;
}

int unit_compile(Unit *unit) {
  int status;

  if (!unit || !unit->lexer || !unit->parser || !unit->source)
    return 1;

  /* a new run releases the nodes of the previous one */
  unit->tree = NULL;
  ir_module_destroy(unit->ir);
  unit->ir = NULL;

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

int unit_preprocess(Unit *unit) {
  int status;

  if (!unit || !unit->lexer || !unit->source)
    return 1;
  unit->tree = NULL;
  ir_module_destroy(unit->ir);
  unit->ir = NULL;
  status = lexer_scan_pp(unit->lexer, unit->source);
  if (status != 0)
    return status > 0 ? status : 1;
  status = preprocess_run(unit->lexer);
  if (status != 0)
    return status > 0 ? status : 1;
  status = include_splice(unit->lexer);
  if (status != 0)
    return status > 0 ? status : 1;
  return 0;
}

int unit_dump_pp(Unit *unit, FILE *out) {
  int at_line_start = 1;
  if (!unit || !unit->lexer || !out)
    return -1;
  for (size_t i = 0; i < unit->lexer->pp_count; i++) {
    const Token *t = unit->lexer->pp_tokens[i];
    if (!t)
      continue;
    if (t->kind == TOKEN_PP_NEWLINE) {
      fputc('\n', out);
      at_line_start = 1;
      continue;
    }
    if (!at_line_start)
      fputc(' ', out);
    if (t->spelling)
      fputs(t->spelling, out);
    at_line_start = 0;
  }
  return ferror(out) ? -1 : 0;
}

int unit_lower(Unit *unit) {
  IrModule *module = NULL;
  int status;

  if (!unit)
    return 1;
  ir_module_destroy(unit->ir);
  unit->ir = NULL;
  status = lower_unit(unit, &module);
  if (status != 0)
    return status > 0 ? status : 1;
  if (cfg_build(module) != 0 || ssa_verify(module) != 0) {
    source_error(unit->source, 1, 1, "IR verification failed");
    ir_module_destroy(module);
    return 1;
  }
  if (opt_run_default_with_trace(module, unit->config.trace_passes) != 0 ||
      ir_materialize_phi_globals(module) != 0) {
    source_error(unit->source, 1, 1, "IR optimization failed");
    ir_module_destroy(module);
    return 1;
  }
  if (unit->config.cff) {
    if (opt_pass_cff(module) < 0) {
      source_error(unit->source, 1, 1, "control-flow flattening failed");
      ir_module_destroy(module);
      return 1;
    }
    if (cfg_build(module) != 0 || ssa_verify(module) != 0) {
      source_error(unit->source, 1, 1, "IR verification failed after CFF");
      ir_module_destroy(module);
      return 1;
    }
  }
  for (IrFunction *f = module->first; f; f = ir_func_successor(f))
    if (cfg_sort_blocks(f) != 0)
      break;
  if (cfg_build(module) != 0 || ssa_verify(module) != 0) {
    source_error(unit->source, 1, 1, "IR optimization failed");
    ir_module_destroy(module);
    return 1;
  }
  unit->ir = module;
  return 0;
}
