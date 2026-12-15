/*
 * C99 translation phase 4 driver: directives are dispatched line by line
 * (directive.c) and every other logical line is macro-expanded (expand.c).
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/preprocess.h"

/* The conditional-group state lives in directive.c; this task's file list
   is closed, so the driver declares the hooks here.  The #line adjustment
   is per-Source state (source->line_delta, 6.10.4p4). */
extern void conditional_reset(void);
extern bool conditional_active(void);
extern int conditional_finish(Source* source);

int preprocess_directive(Lexer* lexer) {
  /*
   * Parser facing hook: the legacy token path calls this when it meets a
   * `#`.  Directive handling lives in preprocess_run; the legacy path does
   * not run it, so this hook is a no-op.
   */
  (void)lexer;
  return 0;
}

/*
 * The #line adjustment (6.10.4p4) is applied after expansion has fixed
 * the use-site locations: every token copied since `first` reports its
 * line shifted by `delta`.
 */
static void apply_line_delta(PpTokenList* out, size_t first, int delta) {
  if (delta == 0)
    return;
  for (size_t k = first; k < out->count; ++k) {
    out->items[k]->line += delta;
    out->items[k]->end_line += delta;
  }
}

int preprocess_run(Lexer* lexer) {
  if (!lexer || !lexer->pp_source)
    return -1;
  Source* source = lexer->pp_source;

  if (!lexer->pp_macros) {
    lexer->pp_macros = macro_table_create();
    if (!lexer->pp_macros)
      return source_error(source, 1, 1, "out of memory while preprocessing");
  } else
    macro_table_clear(lexer->pp_macros);
  conditional_reset();

  Token** toks = lexer->pp_tokens;
  size_t count = lexer->pp_count;
  PpTokenList out = { NULL, 0, 0 };
  int status = 0;

  for (size_t i = 0; i < count;) {
    const Token* tok = toks[i];
    if (tok->kind == TOKEN_PP_NEWLINE) {
      size_t first = out.count;
      Token* copy = macro_token_clone(tok);
      if (!copy || pp_token_list_push(&out, copy) != 0) {
        token_destroy(copy);
        status = pp_located_error(source, tok,
          "out of memory while preprocessing");
        break;
      }
      apply_line_delta(&out, first, source->line_delta);
      ++i;
      continue;
    }

    size_t end = i;
    while (end < count && toks[end]->kind != TOKEN_PP_NEWLINE)
      ++end;

    if (pp_is_hash_token(tok) && tok->line_start) {
      /* the directive line itself keeps the numbering in force before
         it; a #line moves only the lines that follow */
      int delta = source->line_delta;
      status = directive_handle(lexer, source, toks, i, end);
      if (status == -1)
        status = pp_located_error(source, tok,
          "out of memory while preprocessing");
      if (status != 0)
        break;
      /* the newline of a directive line is kept, so lines stay separated */
      if (end < count) {
        Token* copy = macro_token_clone(toks[end]);
        if (!copy || pp_token_list_push(&out, copy) != 0) {
          token_destroy(copy);
          status = pp_located_error(source, tok,
            "out of memory while preprocessing");
          break;
        }
        apply_line_delta(&out, out.count - 1, delta);
      }
      i = end + 1;
    } else if (!conditional_active()) {
      /* a line inside a skipped group is dropped without expansion; only
         its newline is kept, so lines stay separated (6.10.1p6) */
      if (end < count) {
        size_t first = out.count;
        Token* copy = macro_token_clone(toks[end]);
        if (!copy || pp_token_list_push(&out, copy) != 0) {
          token_destroy(copy);
          status = pp_located_error(source, tok,
            "out of memory while preprocessing");
          break;
        }
        apply_line_delta(&out, first, source->line_delta);
      }
      i = end + 1;
    } else {
      size_t first = out.count;
      size_t next = i;
      int expanded = expand_range(lexer, toks, i, count, NULL, &out, &next, 0,
        NULL);
      if (expanded == -1) {
        status = pp_located_error(source, tok,
          "out of memory while expanding macros");
        break;
      }
      if (expanded > 0) {
        status = expanded;
        break;
      }
      apply_line_delta(&out, first, source->line_delta);
      i = next;
    }
  }

  if (status == 0)
    /* the tokens are still alive here for the opener locations */
    status = conditional_finish(source);

  if (status != 0) {
    pp_token_list_destroy(&out);
    return status;
  }

  lexer_pp_take(lexer, out.items, out.count);
  return 0;
}
