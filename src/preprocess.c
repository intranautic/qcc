/*
 * C99 translation phase 4 driver: directives are dispatched line by line
 * (directive.c) and every other logical line is macro-expanded (expand.c).
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/config.h"
#include "qcc/preprocess.h"
#include "qcc/source.h"
#include "qcc/token.h"

extern int include_process(Lexer *lexer, Source *includer,
                           const Token *directive, const char *filename,
                           int angled);

/*
 * The #line adjustment (6.10.4p4) is applied after expansion has fixed
 * the use-site locations: every token copied since `first` reports its
 * line shifted by `delta`.
 */
static void apply_line_delta(PpTokenList *out, size_t first, int delta) {
  if (delta == 0)
    return;
  for (size_t k = first; k < out->count; ++k) {
    out->items[k]->line += delta;
    out->items[k]->end_line += delta;
  }
}

static const char windows_compat_directives[] =
    "#define __pragma(...)\n"
    "#define _Pragma(...)\n"
    "#define __builtin_va_list char *\n"
    "#define __has_feature(...) 0\n"
    "#define __has_extension(...) 0\n"
    "#define __has_builtin(...) 0\n"
    "#define __has_attribute(...) 0\n"
    "#define __has_c_attribute(...) 0\n"
    "#define __has_cpp_attribute(...) 0\n"
    "#define __has_declspec_attribute(...) 0\n"
    "#define __building_module(...) 0\n";

static int apply_cli_directives(Lexer *lexer, Source *source) {
  const Config *config = lexer->config;
  size_t total = 0;
  char *text;
  size_t used = 0;
  Source *cmd;
  Token **saved_tokens;
  size_t saved_count, saved_capacity, saved_index;
  Source *saved_source;
  int status = 0;
  size_t compat =
      (config && config_windows_target(config))
          ? sizeof windows_compat_directives - 1
          : 0;

  if (!config || (config->pp_directive_count == 0 && compat == 0))
    return 0;
  for (size_t i = 0; i < config->pp_directive_count; i++)
    total += strlen(config->pp_directives[i]);
  text = (char *)malloc(total + compat + 1);
  if (!text)
    return source_error(source, 1, 1, "out of memory while preprocessing");
  for (size_t i = 0; i < config->pp_directive_count; i++) {
    size_t n = strlen(config->pp_directives[i]);
    memcpy(text + used, config->pp_directives[i], n);
    used += n;
  }
  if (compat != 0) {
    memcpy(text + used, windows_compat_directives, compat);
    used += compat;
  }
  text[used] = '\0';
  cmd = source_create_memory("<command-line>", text, used);
  free(text);
  if (!cmd)
    return source_error(source, 1, 1, "out of memory while preprocessing");

  saved_tokens = lexer->pp_tokens;
  saved_count = lexer->pp_count;
  saved_capacity = lexer->pp_capacity;
  saved_index = lexer->pp_index;
  saved_source = lexer->pp_source;
  lexer->pp_tokens = NULL;
  lexer->pp_count = 0;
  lexer->pp_capacity = 0;
  lexer->pp_index = 0;
  lexer->pp_source = NULL;

  if (lexer_scan_pp(lexer, cmd) != 0) {
    status = 1;
  } else {
    Token **toks = lexer->pp_tokens;
    size_t count = lexer->pp_count;
    for (size_t i = 0; i < count && status == 0;) {
      size_t end;
      if (toks[i]->kind == TOKEN_PP_NEWLINE) {
        i++;
        continue;
      }
      end = i;
      while (end < count && toks[end]->kind != TOKEN_PP_NEWLINE)
        end++;
      if (pp_is_hash_token(toks[i]) && toks[i]->line_start)
        status = directive_handle(lexer, cmd, toks, i, end);
      i = end < count ? end + 1 : end;
    }
  }
  for (size_t i = 0; i < lexer->pp_count; i++)
    token_destroy(lexer->pp_tokens[i]);
  free(lexer->pp_tokens);
  lexer->pp_tokens = saved_tokens;
  lexer->pp_count = saved_count;
  lexer->pp_capacity = saved_capacity;
  lexer->pp_index = saved_index;
  lexer->pp_source = saved_source;
  source_destroy(cmd);
  return status;
}

static int process_forced_includes(Lexer *lexer, Source *source,
                                   PpTokenList *out) {
  const Config *config = lexer->config;
  Source *cmd;
  int status = 0;

  if (!config || config->forced_include_count == 0)
    return 0;
  /* A forced include searches the working directory first (like GCC's
     command-line pseudo-source) and then the normal quoted search chain.
     Using a pseudo-source with no slash for the includer also gives
     diagnostics the <command-line> location. */
  cmd = source_create_memory("<command-line>", "", 0);
  if (!cmd)
    return source_error(source, 1, 1, "out of memory while including");
  for (size_t i = 0; i < config->forced_include_count; i++) {
    const struct forced_include *entry = &config->forced_includes[i];
    Token *directive = token_create_pp(TOKEN_PP_IDENTIFIER, "include", 7);
    struct include_pending *record;
    if (!directive) {
      status = source_error(cmd, 1, 1, "out of memory while including");
      break;
    }
    directive->line = 1;
    directive->column = 1;
    directive->origin = cmd;
    status = include_process(lexer, cmd, directive, entry->path, 0);
    token_destroy(directive);
    if (status != 0)
      break;
    record = lexer->pending;
    if (!record)
      continue;
    lexer->pending = record->next;
    if (entry->macros_only) {
      for (size_t k = 0; k < record->count; k++)
        token_destroy(record->items[k]);
    } else {
      for (size_t k = 0; k < record->count; k++) {
        if (pp_token_list_push(out, record->items[k]) != 0) {
          for (size_t j = k; j < record->count; j++)
            token_destroy(record->items[j]);
          free(record->items);
          free(record);
          status = source_error(cmd, 1, 1, "out of memory while including");
          goto done;
        }
      }
    }
    free(record->items);
    free(record);
  }
done:
  source_destroy(cmd);
  return status;
}

int preprocess_run(Lexer *lexer) {
  if (!lexer || !lexer->pp_source)
    return -1;
  Source *source = lexer->pp_source;

  if (!lexer->pp_macros) {
    lexer->pp_macros = macro_table_create();
    if (!lexer->pp_macros)
      return source_error(source, 1, 1, "out of memory while preprocessing");
  } else
    macro_table_clear(lexer->pp_macros);
  conditional_reset();

  int status = apply_cli_directives(lexer, source);
  if (status != 0)
    return status;

  Token **toks = lexer->pp_tokens;
  size_t count = lexer->pp_count;
  PpTokenList out = {NULL, 0, 0};
  status = process_forced_includes(lexer, source, &out);
  if (status != 0) {
    pp_token_list_destroy(&out);
    return status;
  }

  for (size_t i = 0; i < count;) {
    const Token *tok = toks[i];
    if (tok->kind == TOKEN_PP_NEWLINE) {
      size_t first = out.count;
      Token *copy = macro_token_clone(tok);
      if (!copy || pp_token_list_push(&out, copy) != 0) {
        token_destroy(copy);
        status =
            pp_located_error(source, tok, "out of memory while preprocessing");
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
        status =
            pp_located_error(source, tok, "out of memory while preprocessing");
      if (status != 0)
        break;
      /* the newline of a directive line is kept, so lines stay separated */
      if (end < count) {
        Token *copy = macro_token_clone(toks[end]);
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
        Token *copy = macro_token_clone(toks[end]);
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
      int expanded =
          expand_range(lexer, toks, i, count, NULL, &out, &next, 0, NULL);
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
