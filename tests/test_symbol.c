#include <assert.h>
#include <string.h>

#include "qcc/symbol.h"

static Token* ident(const char* spelling) {
  Token* token = token_create_pp(TOKEN_PP_IDENTIFIER, spelling, strlen(spelling));
  assert(token != NULL);
  return token;
}

int main(void) {
  Symtab* table = symtab_create();
  Token* x = ident("x");
  Token* x_again = ident("x");
  Symbol* outer;
  Symbol* inner;

  assert(table != NULL);
  assert(scope_typedef_lookup(table->global, "int") == pred_int);
  assert(scope_typedef_lookup(table->global, "__builtin_va_list") == pred_va_list);
  assert(scope_typedef_lookup(table->global, "missing") == NULL);

  outer = symbol_create(STORE_AUTO, pred_int, x);
  assert(outer != NULL);
  assert(strcmp(symbol_name(x), "x") == 0);
  assert(symbol_name(NULL) == NULL);
  assert(symtab_install(table, outer) >= 0);
  assert(outer->scope == table->current);
  assert(scope_lookup_local(table->global, x) == outer);
  assert(scope_lookup(table->current, x_again) == outer);

  symtab_enter(table);
  inner = symbol_create(STORE_AUTO, pred_long, x_again);
  assert(inner != NULL);
  assert(symtab_install(table, inner) >= 0);
  assert(scope_lookup_local(table->current, x) == inner);
  assert(scope_lookup(table->current, x) == inner);
  assert(scope_lookup_local(table->global, x_again) == outer);
  symtab_leave(table);
  assert(scope_lookup(table->current, x) == outer);

  assert(symtab_remove(table, outer) >= 0);
  assert(scope_lookup_local(table->global, x) == NULL);
  assert(scope_lookup(table->global, x) == NULL);

  symtab_enter(table);
  assert(scope_typedef_install(table->current, "myint", pred_long) == 0);
  assert(scope_typedef_lookup(table->current, "myint") == pred_long);
  assert(scope_typedef_lookup(table->current, "int") == pred_int);
  assert(scope_typedef_lookup(table->current, "__builtin_va_list") ==
         pred_va_list);
  assert(scope_typedef_lookup(table->current, "myint_extra") == NULL);
  symtab_leave(table);
  assert(scope_typedef_lookup(table->current, "myint") == NULL);

  /* Whole-name lookup: a longer typedef name must not shadow its prefix. */
  assert(scope_typedef_install(table->current, "intx", pred_long) == 0);
  assert(scope_typedef_lookup(table->current, "int") == pred_int);
  assert(scope_typedef_lookup(table->current, "intx") == pred_long);

  assert(scope_typedef_install(NULL, "bad", pred_int) < 0);
  assert(scope_typedef_lookup(NULL, "int") == NULL);

  symtab_destroy(table);
  token_destroy(x);
  token_destroy(x_again);
  return 0;
}
