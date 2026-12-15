#ifndef LEXER_H_
#define LEXER_H_

#include <stddef.h>

#include "qcc/hashmap.h"
#include "qcc/list.h"
#include "qcc/token.h"
#include "qcc/macro.h"
#include "qcc/source.h"

#include "qcc/config.h"

typedef struct lexer Lexer;
struct lexer {
  Hashmap* keywords;
  Hashmap* macros;
  List* expand;
  List* sources;
  Token* cache;

  /* preprocessing token scan, independent of the parser facing api above */
  Token** pp_tokens;
  size_t pp_count;
  size_t pp_capacity;
  size_t pp_index;
};

/* constructor/destructor methods for lexer */
Lexer* lexer_create(void);
void lexer_destroy(Lexer* lexer);

/* register source for lexer */
int lexer_register(Lexer* lexer, Source* source);

/* return a token and move up pointer */
Token* lexer_get(Lexer* lexer);

/* return or update token peek cache */
Token* lexer_peek(Lexer* lexer);

/* eat cache or literal token */
void lexer_eat(Lexer* lexer);

/* eat and return kind, no need for explicit memory management */
int lexer_advance(Lexer* lexer);

/*
 * Scan `source` into C99 preprocessing tokens (5.1.1.2 phases 1-3, 6.4).
 * Fills `source` through source_fill, translates it through source_translate
 * and replaces any previous scan.  `source` stays owned by the caller.
 * Returns 0 on success, a positive status after a located diagnostic on
 * stderr and -1 on a programming error.
 */
int lexer_scan_pp(Lexer* lexer, Source* source);

/* borrowed preprocessing token, NULL once the scan is exhausted */
const Token* lexer_next_pp(Lexer* lexer);
#endif // LEXER_H_
