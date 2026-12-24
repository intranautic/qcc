#ifndef MACRO_H_
#define MACRO_H_

#include <stdbool.h>
#include <stddef.h>

#include "qcc/token.h"

typedef struct macro Macro;
struct macro {
  enum { MACRO_OBJECT, MACRO_FUNCTION } kind;
  char *name;    /* owned NUL terminated macro name */
  char **params; /* owned NUL terminated parameter names, function-like only */
  size_t param_count;  /* number of named parameters, function-like only */
  int is_variadic;     /* function-like macro ends in ... */
  Token **replacement; /* owned array of owned replacement tokens */
  size_t count;        /* number of replacement tokens */
};

/*
 * Object-like macro table.  One table belongs to a Lexer and is filled by
 * preprocess_run.  Lookups compare whole names, so a macro name is never
 * matched by a shorter prefix of it.
 */
typedef struct macro_table MacroTable;
struct macro_table {
  Macro **entries;
  size_t count;
  size_t capacity;
};

MacroTable *macro_table_create(void);
void macro_table_destroy(MacroTable *table);
void macro_table_clear(MacroTable *table);
Macro *macro_table_find(MacroTable *table, const char *name);
/* takes ownership of `macro`, returns -1 on a programming error */
int macro_table_insert(MacroTable *table, Macro *macro);
/* drops the macro named `name`, returns -1 when there is none */
int macro_table_remove(MacroTable *table, const char *name);

/* deep copy of a preprocessing token, spelling and location included */
Token *macro_token_clone(const Token *token);

/*
 * Build an object-like macro owning copies of `replacement[0..count)`.
 * Returns NULL when out of memory.
 */
Macro *macro_create_object(const char *name, Token **replacement, size_t count);

/*
 * Build a function-like macro owning copies of the `param_count` parameter
 * names in `params` and of `replacement[0..count)`.  Returns NULL when out
 * of memory.
 */
Macro *macro_create_function(const char *name, char *const *params,
                             size_t param_count, int is_variadic,
                             Token **replacement, size_t count);
void macro_destroy(Macro *macro);

#endif // MACRO_H_
