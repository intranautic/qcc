#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include "qcc/symbol.h"
#include "qcc/initalloc.h"

static Scope* scope_create(Scope* upref) {
  Scope* scope = (Scope *)malloc(sizeof(Scope));
  scope->lookup = hashmap_create();
  scope->typeref = hashmap_create();
  scope->upref = upref;
  scope->subscope = NULL;
  return scope;
}

// deallocates all children scopes as well
static void scope_destroy(Scope* scope) {
  if (!scope)
    return;

  Scope* tmp=0;
  while (tmp = list_fpop(&scope->subscope)) {
    if (tmp == (Scope *)-1)
      break;
    scope_destroy(tmp); 
  }

  hashmap_destroy(scope->lookup);
  hashmap_destroy(scope->typeref);
  free(scope);
  return;
}

static int scope_typedef(Scope* scope, const char* name, Type* type) {
  int result;
  if (!scope)
    return -1;
  result = hashmap_insert(scope->typeref, &(Entry) {
    .key = name,
    .value = (void *)type
  });
  return result < 0 ? -1 : 0;
}

/*
 * Exact key lookup.
 *
 * hashmap_retrieve() compares with strncmp() over the length of the searched
 * key, so a stored key that merely starts with the searched one would match.
 * A scope lookup must compare whole names, so probe the same way
 * hashmap_insert() does and compare with strcmp().
 */
static Entry* scope_entry(Hashmap* map, const char* key) {
  hash_t index;

  if (!map || !key)
    return NULL;

  index = hashmap_hash(key, map->capacity);
  for (size_t probes = 0; probes < map->capacity && map->entries[index].key; probes++) {
    if (map->entries[index].key != HASHMAP_TOMB &&
        strcmp(map->entries[index].key, key) == 0)
      return &map->entries[index];
    index = (index + 1) % map->capacity;
  }
  return NULL;
}

/* --- public symbol object api --- */
const char* symbol_name(const Token* ident) {
  if (!ident)
    return NULL;
  // preprocessed tokens carry their name in `spelling`
  return ident->spelling ? ident->spelling : ident->value.ident;
}

Symbol* symbol_create(int store, Type* type, Token* ident) {
  Symbol* symbol = (Symbol *)calloc(1, sizeof(Symbol));

  if (!symbol)
    return NULL;

  symbol->storage = store;
  symbol->type = type;
  symbol->ident = ident;
  // assigned scope when installed into symbol table
  symbol->scope = NULL;

  symbol->id = 0;
  symbol->kind = SYMBOL_OBJECT;
  symbol->linkage = SYMBOL_LINKAGE_NONE;
  symbol->duration = SYMBOL_DURATION_AUTOMATIC;
  symbol->defined = false;
  symbol->tentative = false;
  symbol->is_parameter = false;

  return symbol;
}

void symbol_destroy(Symbol* symbol) {
  if (symbol)
    free(symbol);
  return;
}

/* --- public symbol table api --- */
static void install_predicates(Scope* scope) {
  scope_typedef(scope, "void", pred_void);
  scope_typedef(scope, "_Bool", pred_bool);
  scope_typedef(scope, "char", pred_char);
  scope_typedef(scope, "short", pred_short);
  scope_typedef(scope, "int", pred_int);
  scope_typedef(scope, "long", pred_long);
  scope_typedef(scope, "float", pred_float);
  scope_typedef(scope, "double", pred_double);
  scope_typedef(scope, "__builtin_va_list", pred_va_list);
  scope_typedef(scope, "__SIZE_TYPE__", pred_ulong);
  scope_typedef(scope, "__PTRDIFF_TYPE__", pred_long);
  scope_typedef(scope, "__WCHAR_TYPE__", pred_int);
  scope_typedef(scope, "__WINT_TYPE__", pred_uint);
  scope_typedef(scope, "__INTMAX_TYPE__", pred_long);
  scope_typedef(scope, "__UINTMAX_TYPE__", pred_ulong);
  scope_typedef(scope, "__INTPTR_TYPE__", pred_long);
  scope_typedef(scope, "__UINTPTR_TYPE__", pred_ulong);
  scope_typedef(scope, "__INT8_TYPE__", pred_char);
  scope_typedef(scope, "__UINT8_TYPE__", pred_uchar);
  scope_typedef(scope, "__INT16_TYPE__", pred_short);
  scope_typedef(scope, "__UINT16_TYPE__", pred_ushort);
  scope_typedef(scope, "__INT32_TYPE__", pred_int);
  scope_typedef(scope, "__UINT32_TYPE__", pred_uint);
  scope_typedef(scope, "__INT64_TYPE__", pred_long);
  scope_typedef(scope, "__UINT64_TYPE__", pred_ulong);
  scope_typedef(scope, "__SIG_ATOMIC_TYPE__", pred_int);
  return;
}

Symtab* symtab_create(void) {
  Symtab* table = (Symtab *)malloc(sizeof(Symtab));
  table->tag = scope_create(NULL);
  table->current = table->global = scope_create(NULL);
  table->symbols = NULL;
  table->symbol_count = 0;
  table->symbol_capacity = 0;
  // install predicate types into global scope
  install_predicates(table->global);
  return table;
}

void symtab_reset(Symtab* table) {
  size_t i;

  if (!table)
    return;

  for (i = 0; i < table->symbol_count; i++)
    symbol_destroy(table->symbols[i]);
  free(table->symbols);
  table->symbols = NULL;
  table->symbol_count = 0;
  table->symbol_capacity = 0;

  scope_destroy(table->tag);
  scope_destroy(table->global);
  table->tag = scope_create(NULL);
  table->current = table->global = scope_create(NULL);
  install_predicates(table->global);
  return;
}

void symtab_destroy(Symtab* table) {
  if (table) {
    size_t i;

    // the table owns every installed symbol
    for (i = 0; i < table->symbol_count; i++)
      symbol_destroy(table->symbols[i]);
    free(table->symbols);

    scope_destroy(table->tag);
    scope_destroy(table->global);
    free(table);
  }
  return;
}

void symtab_enter(Symtab* table) {
  if (table) {
    list_fpush(
      &table->current->subscope,
      scope_create(table->current)
    );
    table->current = (Scope *)list_top(table->current->subscope);
  }
  return;
}

void symtab_leave(Symtab* table) {
  if (table)
    table->current = table->current->upref;
  return;
}

int symtab_install(Symtab* table, Symbol* symbol) {
  const char* key;
  int index;

  if (!table || !symbol)
    return -1;

  key = symbol_name(symbol->ident);
  if (!key)
    return -1;

  symbol->scope = table->current;
  index = hashmap_insert(
    table->current->lookup,
    &(Entry) {
      .key = key,
      .value = symbol
    }
  );
  if (index < 0)
    return -1;

  if (table->symbol_count == table->symbol_capacity) {
    size_t capacity = table->symbol_capacity ? table->symbol_capacity * 2 : 32;
    Symbol** symbols =
      (Symbol **)realloc(table->symbols, capacity * sizeof(Symbol *));
    if (!symbols)
      return -1;
    table->symbols = symbols;
    table->symbol_capacity = capacity;
  }
  table->symbols[table->symbol_count++] = symbol;

  return index;
}

int symtab_remove(Symtab* table, Symbol* symbol) {
  if (!table || !symbol)
    return -1;

  return hashmap_remove(
    table->current->lookup,
    symbol_name(symbol->ident)
  );
}

/* lookup an identifier in `scope` only */
Symbol* scope_lookup_local(Scope* scope, Token* ident) {
  Entry* result = scope_entry(scope ? scope->lookup : NULL, symbol_name(ident));

  return (result) ? (Symbol *)result->value : NULL;
}

/* lookup an identifier from a given scope, walking outwards */
Symbol* scope_lookup(Scope* scope, Token* ident) {
  Symbol* symbol;

  if (!scope)
    return NULL;

  symbol = scope_lookup_local(scope, ident);
  return (symbol) ? symbol : scope_lookup(scope->upref, ident);
}

int scope_typedef_install(Scope* scope, const char* name, Type* type) {
  if (!scope || !name || !*name || !type)
    return -1;
  return scope_typedef(scope, name, type);
}

Type* scope_typedef_lookup(Scope* scope, const char* name) {
  if (!name)
    return NULL;
  for (; scope; scope = scope->upref) {
    Entry* entry = scope_entry(scope->typeref, name);
    if (entry)
      return (Type*)entry->value;
  }
  return NULL;
}
