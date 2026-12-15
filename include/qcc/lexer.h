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
  Source* pp_source;      /* borrowed source of the current pp scan */
  MacroTable* pp_macros;  /* object-like macro table filled by preprocess_run */

  /* include machinery (include.c): nesting depth, owned resolved header
     paths and header streams waiting to be spliced at their marked newline */
  size_t include_depth;
  List* include_paths;
  struct include_pending* pending;
  /* borrowed driver configuration supplying the -I and system search paths */
  const Config* config;
};

/*
 * One preprocessed header stream waiting to be spliced into the enclosing
 * scan: `marker` names the header Source whose origin marks the newline of
 * the #include directive line; the splice replaces that newline with
 * `items` followed by the newline itself.
 */
struct include_pending {
  Source* marker;                /* borrowed header Source */
  Token** items;                 /* owned preprocessed header tokens */
  size_t count;
  struct include_pending* next;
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

/*
 * Install `tokens` (an owned array of owned tokens) as the current
 * preprocessing token sequence and release the previous one.  Used by
 * preprocess_run, which consumes the scan and produces the expanded sequence.
 */
void lexer_pp_take(Lexer* lexer, Token** tokens, size_t count);

/*
 * Classify every preprocessing token of the current scan as a C token
 * (C99 6.4) in place: `cclass` and `is_keyword` are filled, then adjacent
 * string literals are concatenated (5.1.1.2 phase 7) and the consumed
 * tokens are dropped from the sequence.  Returns 0 on success, a positive
 * status for a located literal diagnostic and -1 on a programming error.
 */
int lexer_classify(Lexer* lexer);

/*
 * Concatenate adjacent TOKEN_PP_STRING tokens of `toks[0..count)` into the
 * first token of each run -- whitespace, comments and newlines may lie
 * between the pieces -- removing the other tokens: compaction shifts the
 * survivors left, so the vacated slots form the array tail and the caller
 * can trim its count.  A string or character literal that is wide (L"...",
 * L'...'), contains a universal character name, or carries an escape C99
 * does not define is a located diagnostic reported through `source` against
 * the offending token.  No literal value is folded; spellings are the only
 * thing changed.  Returns 0 on success, a positive status for the first
 * located diagnostic and -1 on a programming error.
 */
int literal_convert(Token** toks, size_t count, Source* source);

/*
 * Check whether `text[0..n)` spells exactly one preprocessing token
 * (C99 6.4); `kind` receives its token kind when it is not NULL.  Returns
 * false when the text is empty or spans more than one token, which is
 * what a ## paste must not produce (6.10.3.3).
 */
bool lexer_pp_single_token(const char* text, size_t n, int* kind);
#endif // LEXER_H_
