#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/preprocess.h"
#include "qcc/lexer.h"
#include "qcc/macro.h"
#include "qcc/source.h"
#include "qcc/token.h"

/* growing array of owned preprocessing tokens */
typedef struct {
  Token** items;
  size_t count;
  size_t capacity;
} TokenList;

static int token_list_push(TokenList* list, Token* token) {
  if (!token)
    return -1;

  if (list->count == list->capacity) {
    size_t capacity = list->capacity ? list->capacity * 2 : 64;
    Token** grown = realloc(list->items, capacity * sizeof(Token*));
    if (!grown)
      return -1;
    list->items = grown;
    list->capacity = capacity;
  }

  list->items[list->count++] = token;
  return 0;
}

static void token_list_destroy(TokenList* list) {
  for (size_t i = 0; i < list->count; ++i)
    token_destroy(list->items[i]);
  free(list->items);
  list->items = NULL;
  list->count = 0;
  list->capacity = 0;
  return;
}

/*
 * Names that are currently being replaced (C99 6.10.3.4): a name in this set
 * is not replaced again while the replacement list that produced it is being
 * rescanned, which is what makes a recursive reference terminate.
 */
typedef struct hide_set {
  const char* name;
  const struct hide_set* next;
} HideSet;

static bool hide_set_contains(const HideSet* set, const char* name) {
  for (; set; set = set->next)
    if (!strcmp(set->name, name))
      return true;
  return false;
}

/* `#` and its digraph spelling `%:` */
static bool is_hash_token(const Token* token) {
  return token->kind == TOKEN_PP_PUNCTUATOR
    && (!strcmp(token->spelling, "#") || !strcmp(token->spelling, "%:"));
}

static bool is_lparen_token(const Token* token) {
  return token->kind == TOKEN_PP_PUNCTUATOR
    && !strcmp(token->spelling, "(");
}

static int located_error(Source* source, const Token* at, const char* message) {
  return source_error(source, at->line, at->column, "%s", message);
}

/*
 * Append `toks[begin, end)` to `out`, replacing every object-like macro name
 * that is defined and not hidden.  The replacement list of a macro is
 * rescanned with the macro name added to the hide set.
 *
 * Every token produced by an expansion reports the location of the macro name
 * at the use site, which is the location a diagnostic about the expansion
 * should point at.
 */
static int expand_range(Lexer* lexer, Token** toks, size_t begin, size_t end,
                        const HideSet* set, TokenList* out) {
  for (size_t i = begin; i < end; ++i) {
    const Token* tok = toks[i];

    if (tok->kind == TOKEN_PP_IDENTIFIER
      && !hide_set_contains(set, tok->spelling)) {
      Macro* macro = macro_table_find(lexer->pp_macros, tok->spelling);

      if (macro && macro->kind == MACRO_OBJECT) {
        HideSet node = { macro->name, set };
        size_t first = out->count;

        if (expand_range(lexer, macro->replacement, 0, macro->count,
              &node, out) != 0)
          return -1;

        for (size_t k = first; k < out->count; ++k) {
          Token* produced = out->items[k];
          produced->phys_start = tok->phys_start;
          produced->phys_end = tok->phys_end;
          produced->line = tok->line;
          produced->column = tok->column;
          produced->end_line = tok->end_line;
          produced->end_column = tok->end_column;
          produced->leading_space = false;
          produced->line_start = false;
        }
        if (out->count > first)
          out->items[first]->leading_space = tok->leading_space;
        continue;
      }
    }

    Token* copy = macro_token_clone(tok);
    if (token_list_push(out, copy) != 0) {
      token_destroy(copy);
      return -1;
    }
  }

  return 0;
}

/* C99 6.10.3p2: a redefinition has to be identical to the first definition */
static bool same_replacement(const Macro* macro, Token** toks, size_t count) {
  if (macro->count != count)
    return false;

  for (size_t i = 0; i < count; ++i) {
    const Token* defined = macro->replacement[i];
    const Token* given = toks[i];
    if (defined->kind != given->kind)
      return false;
    if (strcmp(defined->spelling, given->spelling))
      return false;
    if (defined->leading_space != given->leading_space)
      return false;
  }

  return true;
}

/*
 * Handle one directive line.  `toks[begin]` is the `#` of the directive and
 * `end` is the offset of the terminating newline token, or of the end of the
 * scan.  Returns 0 on success and a positive status after a diagnostic.
 */
static int handle_directive(Lexer* lexer, Source* source, Token** toks,
                            size_t begin, size_t end) {
  size_t i = begin + 1;

  /* C99 6.10.7: a `#` alone on a line is a null directive */
  if (i >= end)
    return 0;

  const Token* directive = toks[i];
  if (directive->kind != TOKEN_PP_IDENTIFIER)
    return located_error(source, directive, "unsupported directive");

  int defining;
  if (!strcmp(directive->spelling, "define"))
    defining = 1;
  else if (!strcmp(directive->spelling, "undef"))
    defining = 0;
  else
    return located_error(source, directive, "unsupported directive");

  ++i;
  if (i >= end)
    return located_error(source, directive, "missing macro name");

  const Token* name = toks[i];
  if (name->kind != TOKEN_PP_IDENTIFIER)
    return located_error(source, name, "invalid macro name");
  ++i;

  if (!defining) {
    macro_table_remove(lexer->pp_macros, name->spelling);
    return 0;
  }

  /*
   * A `(` with no white space between it and the macro name introduces a
   * function-like macro, which this frontend does not support yet.
   */
  if (i < end && is_lparen_token(toks[i]) && !toks[i]->leading_space)
    return located_error(source, name, "unsupported function macro");

  size_t count = end - i;
  Macro* existing = macro_table_find(lexer->pp_macros, name->spelling);
  if (existing) {
    if (!same_replacement(existing, toks + i, count))
      return located_error(source, name,
        "macro redefined with a different replacement list");
    return 0;
  }

  Macro* macro = macro_create_object(name->spelling, toks + i, count);
  if (!macro)
    return located_error(source, name, "out of memory while defining a macro");

  if (macro_table_insert(lexer->pp_macros, macro) != 0) {
    macro_destroy(macro);
    return located_error(source, name, "out of memory while defining a macro");
  }

  return 0;
}

/*
 * Parser facing hook: the legacy token path calls this when it meets a `#`.
 * Directive handling lives in preprocess_run, which works on the
 * preprocessing token scan instead.
 */
int preprocess_directive(Lexer* lexer) {
  return 0;
}

int preprocess_run(Lexer* lexer) {
  if (!lexer || !lexer->pp_source)
    return -1;

  Source* source = lexer->pp_source;

  if (!lexer->pp_macros) {
    lexer->pp_macros = macro_table_create();
    if (!lexer->pp_macros)
      return source_error(source, 1, 1,
        "out of memory while preprocessing");
  } else {
    macro_table_clear(lexer->pp_macros);
  }

  Token** toks = lexer->pp_tokens;
  size_t count = lexer->pp_count;
  TokenList out = { NULL, 0, 0 };
  int status = 0;

  for (size_t i = 0; i < count;) {
    const Token* tok = toks[i];

    if (tok->kind == TOKEN_PP_NEWLINE) {
      Token* copy = macro_token_clone(tok);
      if (token_list_push(&out, copy) != 0) {
        token_destroy(copy);
        status = located_error(source, tok,
          "out of memory while preprocessing");
        break;
      }
      ++i;
      continue;
    }

    /* the rest of the logical line */
    size_t end = i;
    while (end < count && toks[end]->kind != TOKEN_PP_NEWLINE)
      ++end;

    if (is_hash_token(tok) && tok->line_start) {
      status = handle_directive(lexer, source, toks, i, end);
      if (status != 0)
        break;
    } else if (expand_range(lexer, toks, i, end, NULL, &out) != 0) {
      status = located_error(source, tok,
        "out of memory while expanding macros");
      break;
    }

    /* the newline of a directive line is kept, so lines stay separated */
    if (end < count) {
      Token* copy = macro_token_clone(toks[end]);
      if (token_list_push(&out, copy) != 0) {
        token_destroy(copy);
        status = located_error(source, toks[end],
          "out of memory while preprocessing");
        break;
      }
    }

    i = end + 1;
  }

  if (status != 0) {
    token_list_destroy(&out);
    return status;
  }

  lexer_pp_take(lexer, out.items, out.count);
  return 0;
}
