#include <stdlib.h>
#include <string.h>

#include "qcc/macro.h"

/*
 * Deep copy of a preprocessing token.  Preprocessing tokens own their
 * spelling, so every token handed to the macro table or to an expansion has
 * to be copied rather than shared.
 */
Token *macro_token_clone(const Token *token) {
  if (!token || !token->spelling)
    return NULL;

  Token *copy =
      token_create_pp(token->kind, token->spelling, strlen(token->spelling));
  if (!copy)
    return NULL;

  copy->length = token->length;
  copy->phys_start = token->phys_start;
  copy->phys_end = token->phys_end;
  copy->line = token->line;
  copy->column = token->column;
  copy->end_line = token->end_line;
  copy->end_column = token->end_column;
  copy->leading_space = token->leading_space;
  copy->line_start = token->line_start;
  copy->origin = token->origin;
  copy->cclass = token->cclass;
  copy->is_keyword = token->is_keyword;
  return copy;
}

Macro *macro_create_object(const char *name, Token **replacement,
                           size_t count) {
  if (!name)
    return NULL;

  Macro *macro = malloc(sizeof(Macro));
  if (!macro)
    return NULL;

  macro->kind = MACRO_OBJECT;
  macro->params = NULL;
  macro->param_count = 0;
  macro->is_variadic = 0;
  macro->replacement = NULL;
  macro->count = 0;

  /* own copy of the name; strdup is avoided to stay inside C99 */
  size_t size = strlen(name) + 1;
  macro->name = malloc(size);
  if (!macro->name) {
    free(macro);
    return NULL;
  }
  memcpy(macro->name, name, size);

  if (count) {
    macro->replacement = calloc(count, sizeof(Token *));
    if (!macro->replacement) {
      free(macro->name);
      free(macro);
      return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
      Token *copy = macro_token_clone(replacement[i]);
      if (!copy) {
        macro->count = i;
        macro_destroy(macro);
        return NULL;
      }
      macro->replacement[i] = copy;
      macro->count = i + 1;
    }
  }

  return macro;
}

Macro *macro_create_function(const char *name, char *const *params,
                             size_t param_count, int is_variadic,
                             Token **replacement, size_t count) {
  if (!name)
    return NULL;

  Macro *macro = malloc(sizeof(Macro));
  if (!macro)
    return NULL;

  macro->kind = MACRO_FUNCTION;
  macro->name = NULL;
  macro->params = NULL;
  macro->param_count = 0;
  macro->is_variadic = is_variadic ? 1 : 0;
  macro->replacement = NULL;
  macro->count = 0;

  /* own copy of the name; strdup is avoided to stay inside C99 */
  size_t size = strlen(name) + 1;
  macro->name = malloc(size);
  if (!macro->name) {
    free(macro);
    return NULL;
  }
  memcpy(macro->name, name, size);

  if (param_count) {
    macro->params = calloc(param_count, sizeof(char *));
    if (!macro->params) {
      macro_destroy(macro);
      return NULL;
    }
    for (size_t i = 0; i < param_count; ++i) {
      size_t param_size = strlen(params[i]) + 1;
      macro->params[i] = malloc(param_size);
      if (!macro->params[i]) {
        macro->param_count = i;
        macro_destroy(macro);
        return NULL;
      }
      memcpy(macro->params[i], params[i], param_size);
      macro->param_count = i + 1;
    }
  }

  if (count) {
    macro->replacement = calloc(count, sizeof(Token *));
    if (!macro->replacement) {
      macro_destroy(macro);
      return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
      Token *copy = macro_token_clone(replacement[i]);
      if (!copy) {
        macro->count = i;
        macro_destroy(macro);
        return NULL;
      }
      macro->replacement[i] = copy;
      macro->count = i + 1;
    }
  }

  return macro;
}

void macro_destroy(Macro *macro) {
  if (!macro)
    return;
  for (size_t i = 0; i < macro->count; ++i)
    token_destroy(macro->replacement[i]);
  free(macro->replacement);
  if (macro->params) {
    for (size_t i = 0; i < macro->param_count; ++i)
      free(macro->params[i]);
    free(macro->params);
  }
  free(macro->name);
  free(macro);
}

MacroTable *macro_table_create(void) {
  MacroTable *table = malloc(sizeof(MacroTable));
  if (!table)
    return NULL;
  table->entries = NULL;
  table->count = 0;
  table->capacity = 0;
  return table;
}

void macro_table_clear(MacroTable *table) {
  if (!table)
    return;
  for (size_t i = 0; i < table->count; ++i)
    macro_destroy(table->entries[i]);
  table->count = 0;
  return;
}

void macro_table_destroy(MacroTable *table) {
  if (!table)
    return;
  macro_table_clear(table);
  free(table->entries);
  free(table);
  return;
}

Macro *macro_table_find(MacroTable *table, const char *name) {
  if (!table || !name)
    return NULL;
  for (size_t i = 0; i < table->count; ++i)
    if (!strcmp(table->entries[i]->name, name))
      return table->entries[i];
  return NULL;
}

int macro_table_insert(MacroTable *table, Macro *macro) {
  if (!table || !macro)
    return -1;

  if (table->count == table->capacity) {
    size_t capacity = table->capacity ? table->capacity * 2 : 16;
    Macro **grown = realloc(table->entries, capacity * sizeof(Macro *));
    if (!grown)
      return -1;
    table->entries = grown;
    table->capacity = capacity;
  }

  table->entries[table->count++] = macro;
  return 0;
}

int macro_table_remove(MacroTable *table, const char *name) {
  if (!table || !name)
    return -1;

  for (size_t i = 0; i < table->count; ++i) {
    if (!strcmp(table->entries[i]->name, name)) {
      macro_destroy(table->entries[i]);
      table->entries[i] = table->entries[table->count - 1];
      table->count--;
      return 0;
    }
  }
  return -1;
}
