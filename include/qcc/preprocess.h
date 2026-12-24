#ifndef PREPROCESS_H_
#define PREPROCESS_H_

#include <stdbool.h>
#include <stddef.h>

#include "qcc/lexer.h"

/*
 * Parser facing hook: the legacy token path calls this when it meets a `#`.
 * Directive handling lives in preprocess_run; the legacy path does not
 * run it, so this hook is a no-op.
 */
int preprocess_directive(Lexer *lexer);

/* --- shared preprocessing internals ------------------------------------
 * Small building blocks used by the driver in preprocess.c, the expansion
 * engine in expand.c and the directive dispatch in directive.c.
 */

/* growing array of owned preprocessing tokens */
typedef struct pp_token_list {
  Token **items; /* owned */
  size_t count;
  size_t capacity;
} PpTokenList;

/* -1 when out of memory; the list takes ownership of `token` */
int pp_token_list_push(PpTokenList *list, Token *token);
void pp_token_list_destroy(PpTokenList *list);

/* names disabled while a replacement list is being rescanned (6.10.3.4) */
typedef struct pp_hide_set {
  const char *name;               /* borrowed */
  const struct pp_hide_set *next; /* borrowed */
} PpHideSet;

bool pp_hide_set_contains(const PpHideSet *set, const char *name);

/* shared token predicates over the preprocessing token spellings */
bool pp_is_hash_token(const Token *token);   /* # or %: */
bool pp_is_lparen_token(const Token *token); /* ( */
bool pp_is_paste_token(const Token *token);  /* ## or %:%: */

/* the predefined macro names (6.10.8p3); `defined`, #ifdef and #ifndef
   must see them as defined even though they have no table entry */
bool pp_is_predefined_name(const char *name);

/* located diagnostic at the token, always returning a positive status */
int pp_located_error(Source *source, const Token *at, const char *message);

/*
 * Directive dispatch (src/directive.c): the directive line
 * toks[begin, end) starts with a `#` at `begin`.  #define, #undef and the
 * null directive are handled, anything else is rejected.  Returns 0 on
 * success, a positive status after a located diagnostic, -1 on a
 * programming error.
 */
int directive_handle(Lexer *lexer, Source *source, Token **toks, size_t begin,
                     size_t end);

/*
 * Macro expansion (src/expand.c): expand toks[begin, end) into `out`,
 * replacing object-like macro names and function-like invocations
 * (C99 6.10.3).  `end` is the array bound; at the top level the scan stops
 * after copying the newline token that closes the logical line, because a
 * function-like invocation may collect its arguments across logical lines.
 * `set` names the macros disabled at this point and `depth` bounds the
 * recursion nest.  `use` is the token of the macro invocation whose
 * replacement is being rescanned, or NULL when the tokens carry their own
 * positions; a predefined name (__LINE__/__FILE__) inside a replacement
 * resolves at `use`.  `*next` receives the index just past the last consumed
 * token.  Returns 0 on success, a positive status after a located
 * diagnostic, -1 on a programming error.
 */
int expand_range(Lexer *lexer, Token **toks, size_t begin, size_t end,
                 const PpHideSet *set, PpTokenList *out, size_t *next,
                 unsigned depth, const Token *use);

/*
 * Conditional-group state (src/directive.c).  The driver resets it before
 * each run and finalizes unterminated #if/#elif groups afterwards; the
 * #line adjustment is per-Source state (source->line_delta, 6.10.4p4).
 */
void conditional_reset(void);
bool conditional_active(void);
int conditional_finish(Source *source);

/*
 * Controlling-expression evaluator (src/ppexpr.c): evaluates toks[0, count)
 * as a #if/#elif constant expression.  Returns 0 and writes the value to
 * *out on success, a positive status after a located diagnostic.
 */
int ppexpr_eval(Lexer *lexer, Token **toks, size_t count, long *out);

/*
 * Run C99 translation phase 4 over the current scan: directives are
 * dispatched line by line and every other logical line is macro-expanded.
 * #define defines object-like and function-like macros (6.10.3), #undef
 * and the null directive are honored, every other directive is rejected.
 * Macro invocations have their arguments prescanned unless they are
 * operands of # or ##, the substituted list is rescanned with the
 * invoking name disabled so recursive references terminate, and tokens are
 * never joined otherwise.  On success the expanded sequence replaces the
 * scan and 0 is returned; a positive status follows a located diagnostic,
 * -1 marks a programming error.
 */
int preprocess_run(Lexer *lexer);

/* splice preprocessed header streams recorded by #include processing */
int include_splice(Lexer *lexer);

#endif // PREPROCESS_H_
