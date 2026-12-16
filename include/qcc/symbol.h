#ifndef SYMBOL_H_
#define SYMBOL_H_

#include <stddef.h>

#include "qcc/token.h"
#include "qcc/type.h"
#include "qcc/hashmap.h"
#include "qcc/list.h"

typedef struct symbol Symbol;
typedef struct scope Scope;
typedef struct symtab Symtab;

/* what a binding designates */
enum {
  SYMBOL_OBJECT = 0,
  SYMBOL_FUNCTION = 1
};

/* linkage (6.2.2) */
enum {
  SYMBOL_LINKAGE_NONE = 0,
  SYMBOL_LINKAGE_INTERNAL,
  SYMBOL_LINKAGE_EXTERNAL
};

/* storage duration (6.2.4) */
enum {
  SYMBOL_DURATION_AUTOMATIC = 0,
  SYMBOL_DURATION_STATIC
};

struct symbol {
  enum {
    STORE_EXTERN,
    STORE_STATIC,
    STORE_AUTO,
    STORE_REGISTER
  } storage;
  Type* type;
  Token* ident;
  Scope* scope;

  /* --- filled in by the semantic checker --- */
  int id;             /* stable binding id in declaration order, 0 unset */
  int kind;           /* SYMBOL_OBJECT or SYMBOL_FUNCTION */
  int linkage;        /* SYMBOL_LINKAGE_* */
  int duration;       /* SYMBOL_DURATION_* */
  bool defined;       /* has an initializer or a function body */
  bool tentative;     /* tentative definition (6.9.2p2) */
  bool is_parameter;  /* declared in a parameter list */
  bool is_enum_const; /* enumerator constant installed by the parser */
  bool is_thread_local; /* thread-local storage duration qualifier */
  long long enum_value;
};

struct scope {
  Hashmap* lookup;
  Hashmap* typeref;
  Scope* upref;
  List* subscope;
};

struct symtab {
  // struct/union/enum tag or file scope
  Scope* tag;
  // global/local scopes and nested block scopes
  Scope* global;
  Scope* current;
  // every symbol installed through symtab_install is owned by the table
  Symbol** symbols;
  size_t symbol_count;
  size_t symbol_capacity;
};

/* symbol constructor/destructor methods */
Symbol* symbol_create(int store, Type* type, Token* ident);
void symbol_destroy(Symbol* symbol);

/* name a symbol is keyed by; preprocessed tokens carry it in `spelling` */
const char* symbol_name(const Token* ident);

/* symbol table constructor/destructor methods */
Symtab* symtab_create(void);
void symtab_destroy(Symtab* table);

/* drop every binding and every nested scope, keeping the table itself */
void symtab_reset(Symtab* table);

/* scope enter/leave operations */
void symtab_enter(Symtab* table);
void symtab_leave(Symtab* table);

/* install a new symbol into the current scope of the symbol table; the table
   takes ownership of the symbol */
int symtab_install(Symtab* table, Symbol* symbol);

/* remove symbol from table */
int symtab_remove(Symtab* table, Symbol* symbol);

/* symbol has ref to scope, use for type-checking in ast */
Symbol* scope_lookup(Scope* scope, Token* ident);

/* look a name up in `scope` alone, without walking the enclosing scopes */
Symbol* scope_lookup_local(Scope* scope, Token* ident);

/* typedef names live in each scope's typeref map */
int scope_typedef_install(Scope* scope, const char* name, Type* type);
Type* scope_typedef_lookup(Scope* scope, const char* name);
#endif // SYMBOL_H_
