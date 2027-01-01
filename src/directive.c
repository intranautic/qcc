/*
 * Directive dispatch (C99 6.10): the #define/#undef/null handling moved
 * from preprocess.c, now also parsing function-like definitions
 * (6.10.3p9): name(params) with no space before the '('.  Conditional
 * groups (6.10.1) live here too: the stack of open groups is consulted
 * by the preprocess_run driver through conditional_active(), and the
 * controlling expressions of #if/#elif are macro-expanded with the
 * operands of `defined` protected, then evaluated by ppexpr.c.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/preprocess.h"
#include "qcc/source.h"

/* the quoted-include splice driver (include.c); its header list is closed,
   so the prototypes live here */
int include_process(Lexer *lexer, Source *includer, const Token *directive,
                    const char *filename, int angled);
int include_next_process(Lexer *lexer, Source *includer,
                         const Token *directive, const char *filename,
                         int angled);
int include_exists(Lexer *lexer, Source *includer, const char *filename,
                   int angled, int next);

/* the replacement lists must agree token for token (6.10.3p2) */
static bool same_replacement(const Macro *macro, Token **toks, size_t count) {
  if (macro->count != count)
    return false;
  for (size_t i = 0; i < count; ++i) {
    if (macro->replacement[i]->kind != toks[i]->kind)
      return false;
    if (strcmp(macro->replacement[i]->spelling, toks[i]->spelling))
      return false;
    if (macro->replacement[i]->leading_space != toks[i]->leading_space)
      return false;
  }
  return true;
}

/* both the kind and the parameter list must agree on a redefinition */
static bool same_definition(const Macro *macro, int is_function_like,
                            char *const *params, size_t param_count,
                            int is_variadic, Token **toks, size_t count) {
  if (is_function_like) {
    if (macro->kind != MACRO_FUNCTION || macro->param_count != param_count ||
        macro->is_variadic != (is_variadic ? 1 : 0))
      return false;
    for (size_t p = 0; p < param_count; ++p)
      if (strcmp(macro->params[p], params[p]))
        return false;
  } else if (macro->kind != MACRO_OBJECT) {
    return false;
  }
  return same_replacement(macro, toks, count);
}

static bool is_parameter_name(char *const *params, size_t count,
                              int is_variadic, const Token *tok) {
  if (tok->kind != TOKEN_PP_IDENTIFIER)
    return false;
  if (is_variadic && !strcmp(tok->spelling, "__VA_ARGS__"))
    return true;
  for (size_t p = 0; p < count; ++p)
    if (!strcmp(params[p], tok->spelling))
      return true;
  return false;
}

/* own copy of `spelling` appended to the parameter array; -1 when out of
   memory */
static int params_push(char ***params, size_t *count, size_t *capacity,
                       const char *spelling) {
  if (*count == *capacity) {
    size_t capacity_grown = *capacity ? *capacity * 2 : 4;
    char **grown = realloc(*params, capacity_grown * sizeof(char *));
    if (!grown)
      return -1;
    *params = grown;
    *capacity = capacity_grown;
  }
  size_t size = strlen(spelling) + 1;
  char *copy = malloc(size);
  if (!copy)
    return -1;
  memcpy(copy, spelling, size);
  (*params)[(*count)++] = copy;
  return 0;
}

static void params_destroy(char **params, size_t count) {
  for (size_t p = 0; p < count; ++p)
    free(params[p]);
  free(params);
}

/*
 * Parse the parameter list of a function-like definition whose '(' is at
 * toks[*i] (C99 6.10.3p5-6): identifiers separated by commas.  Duplicates
 * are diagnosed, and `...` because variadic macros are outside this slice.
 * On success `*params` receives an owned array of `*param_count` names and
 * `*i` the index just past the ')'.  Returns 0, a positive status after a
 * located diagnostic, -1 when out of memory.
 */
static int parse_parameters(Source *source, Token **toks, size_t end, size_t *i,
                            char ***params_out, size_t *param_count_out,
                            int *variadic_out) {
  char **params = NULL;
  size_t count = 0;
  size_t capacity = 0;
  int status = 0;
  int variadic = 0;

  /* step past the '(' the caller stopped at */
  *i += 1;

  /* the empty parameter list (6.10.3p10: F() takes no arguments) */
  if (*i < end && toks[*i]->kind == TOKEN_PP_PUNCTUATOR &&
      !strcmp(toks[*i]->spelling, ")")) {
    *i += 1;
    *params_out = NULL;
    *param_count_out = 0;
    if (variadic_out)
      *variadic_out = 0;
    return 0;
  }

  for (;;) {
    if (*i >= end) {
      status = pp_located_error(source, toks[*i - 1],
                                "missing ')' in macro parameter list");
      goto done;
    }
    const Token *tok = toks[*i];
    if (tok->kind == TOKEN_PP_PUNCTUATOR && !strcmp(tok->spelling, "...")) {
      variadic = 1;
      *i += 1;
      if (*i >= end) {
        status = pp_located_error(source, tok,
                                  "missing ')' in macro parameter list");
        goto done;
      }
      if (!(toks[*i]->kind == TOKEN_PP_PUNCTUATOR &&
            !strcmp(toks[*i]->spelling, ")"))) {
        status = pp_located_error(source, toks[*i],
                                  "expected ')' in macro parameter list");
        goto done;
      }
      *i += 1;
      break;
    }
    if (tok->kind != TOKEN_PP_IDENTIFIER) {
      status = pp_located_error(source, tok, "invalid macro parameter");
      goto done;
    }
    for (size_t p = 0; p < count; ++p)
      if (!strcmp(params[p], tok->spelling)) {
        status = pp_located_error(source, tok, "duplicate macro parameter");
        goto done;
      }
    if (params_push(&params, &count, &capacity, tok->spelling) != 0) {
      status = -1;
      goto done;
    }
    *i += 1;

    if (*i >= end) {
      status = pp_located_error(source, toks[*i - 1],
                                "missing ')' in macro parameter list");
      goto done;
    }
    if (toks[*i]->kind == TOKEN_PP_PUNCTUATOR &&
        !strcmp(toks[*i]->spelling, ")")) {
      *i += 1;
      break;
    }
    if (toks[*i]->kind == TOKEN_PP_PUNCTUATOR &&
        !strcmp(toks[*i]->spelling, ",")) {
      *i += 1;
      continue;
    }
    status = pp_located_error(source, toks[*i],
                              "expected ',' in macro parameter list");
    goto done;
  }

done:
  if (status != 0) {
    params_destroy(params, count);
    return status;
  }
  *params_out = params;
  *param_count_out = count;
  if (variadic_out)
    *variadic_out = variadic;
  return 0;
}

/*
 * Check the replacement list of a function-like definition once here:
 * # must stringize a parameter (6.10.3.2p1) and ## must sit between two
 * tokens (6.10.3.3p1).  Returns 0, a positive status, never -1.
 */
static int check_replacement(Source *source, char *const *params,
                             size_t param_count, int is_variadic, Token **toks,
                             size_t count) {
  for (size_t k = 0; k < count; ++k) {
    const Token *t = toks[k];
    if (pp_is_hash_token(t)) {
      if (k + 1 >= count ||
          !is_parameter_name(params, param_count, is_variadic, toks[k + 1]))
        return pp_located_error(source, t,
                                "'#' is not followed by a macro parameter");
      continue;
    }
    if (pp_is_paste_token(t) && (k == 0 || k + 1 >= count))
      return pp_located_error(source, t,
                              "## at the start or end of a replacement list");
  }
  return 0;
}

/*
 * Handle #define (C99 6.10.3): function-like when the '(' touches the name
 * (6.10.3p9), object-like otherwise.  A redefinition must repeat the
 * parameter list and the replacement exactly (6.10.3p2).
 */
static int handle_define(Lexer *lexer, Source *source, Token **toks, size_t end,
                         const Token *name, size_t i) {
  if (i < end && pp_is_lparen_token(toks[i]) && !toks[i]->leading_space) {
    char **params = NULL;
    size_t param_count = 0;
    int variadic = 0;
    int status = parse_parameters(source, toks, end, &i, &params, &param_count,
                                  &variadic);
    if (status != 0)
      return status;

    size_t count = end - i;
    status = check_replacement(source, params, param_count, variadic, toks + i,
                               count);
    if (status != 0) {
      params_destroy(params, param_count);
      return status;
    }

    Macro *existing = macro_table_find(lexer->pp_macros, name->spelling);
    if (existing) {
      if (!same_definition(existing, 1, params, param_count, variadic, toks + i,
                           count)) {
        params_destroy(params, param_count);
        return pp_located_error(
            source, name, "macro redefined with a different replacement list");
      }
      params_destroy(params, param_count);
      return 0;
    }

    Macro *macro = macro_create_function(name->spelling, params, param_count,
                                         variadic, toks + i, count);
    params_destroy(params, param_count);
    if (!macro)
      return pp_located_error(source, name,
                              "out of memory while defining a macro");
    if (macro_table_insert(lexer->pp_macros, macro) != 0) {
      macro_destroy(macro);
      return pp_located_error(source, name,
                              "out of memory while defining a macro");
    }
    return 0;
  }

  size_t count = end - i;
  /* an object-like replacement pastes too (6.10.3.3); its edges are
     diagnosed the same way as a function-like one */
  for (size_t k = 0; k < count; ++k)
    if (pp_is_paste_token(toks[i + k]) && (k == 0 || k + 1 >= count))
      return pp_located_error(source, toks[i + k],
                              "## at the start or end of a replacement list");
  Macro *existing = macro_table_find(lexer->pp_macros, name->spelling);
  if (existing) {
    if (!same_definition(existing, 0, NULL, 0, 0, toks + i, count))
      return pp_located_error(
          source, name, "macro redefined with a different replacement list");
    return 0;
  }
  Macro *macro = macro_create_object(name->spelling, toks + i, count);
  if (!macro)
    return pp_located_error(source, name,
                            "out of memory while defining a macro");
  if (macro_table_insert(lexer->pp_macros, macro) != 0) {
    macro_destroy(macro);
    return pp_located_error(source, name,
                            "out of memory while defining a macro");
  }
  return 0;
}

/* ---- conditional compilation (C99 6.10.1) ---- */

#define COND_MAX 64

typedef struct {
  bool dead;           /* the enclosing group was skipped when this opened */
  bool taken;          /* an arm of this group has already been active */
  bool in_else;        /* #else was seen for this group */
  bool active;         /* the tokens of this arm are kept */
  const Token *opener; /* the #if/#ifdef/#ifndef token, for diagnostics */
} CondLevel;

static CondLevel cond_stack[COND_MAX];
static size_t cond_depth = 0;

/* the #line adjustment (6.10.4p4) lives in each Source's `line_delta`
   and `line_name`; the drivers apply the delta while copying, and a
   Source owns its rename, freed in source_destroy */

void conditional_reset(void) { cond_depth = 0; }

bool conditional_active(void) {
  return cond_depth == 0 || cond_stack[cond_depth - 1].active;
}

size_t conditional_depth(void) { return cond_depth; }

/* report every group opened at or above `base` as unterminated; the
   include driver checks the balance of one header this way */
int conditional_balance(Source *source, size_t base) {
  if (cond_depth <= base)
    return 0;
  const Token *opener = cond_stack[cond_depth - 1].opener;
  char message[48];
  snprintf(message, sizeof message, "unterminated #%s group", opener->spelling);
  return pp_located_error(source, opener, message);
}

int conditional_finish(Source *source) {
  return conditional_balance(source, 0);
}

/* Parse one #include operand: `<...>` assembled from tokens, or a string
   literal.  On success *filename is allocated and *after is the index just
   past the operand. */
static int parse_header_name(Source *source, const Token *directive,
                             Token **toks, size_t i, size_t end, size_t *after,
                             char **out, int *angled) {
  const Token *operand = toks[i];
  char *filename;
  if (operand->kind == TOKEN_PP_PUNCTUATOR && !strcmp(operand->spelling, "<")) {
    size_t k = i + 1;
    size_t total = 1;
    while (k < end && !(toks[k]->kind == TOKEN_PP_PUNCTUATOR &&
                        !strcmp(toks[k]->spelling, ">"))) {
      total += strlen(toks[k]->spelling);
      k++;
    }
    if (k >= end || k == i + 1)
      return pp_located_error(source, operand, "invalid include operand");
    filename = malloc(total);
    if (!filename)
      return pp_located_error(source, directive,
                              "out of memory while including");
    filename[0] = '\0';
    for (size_t j = i + 1; j < k; j++)
      strcat(filename, toks[j]->spelling);
    *after = k + 1;
    *angled = 1;
  } else {
    const char *s;
    size_t n;
    if (operand->kind != TOKEN_PP_STRING)
      return pp_located_error(source, directive, "invalid include operand");
    s = operand->spelling;
    n = strlen(s);
    if (n < 2)
      return pp_located_error(source, operand, "invalid include operand");
    filename = malloc(n - 1);
    if (!filename)
      return pp_located_error(source, directive,
                              "out of memory while including");
    memcpy(filename, s + 1, n - 2);
    filename[n - 2] = '\0';
    *after = i + 1;
    *angled = 0;
  }
  *out = filename;
  return 0;
}

/*
 * Macro-expand the controlling expression of #if/#elif, keeping the
 * operands of `defined` unexpanded (6.10.1p4), then evaluate it.  The
 * expression occupies toks[expr..end).  Returns 0 with *result set, a
 * positive status after a located diagnostic, -1 when out of memory.
 */
static int eval_condition(Lexer *lexer, Source *source, Token **toks,
                          size_t expr, size_t end, const Token *directive,
                          long *result) {
  PpTokenList expanded = {NULL, 0, 0};
  Token **filtered = NULL;
  Token *synthetic = NULL;
  size_t filtered_count = 0;
  size_t synth_count = 0;
  size_t total = lexer->pp_count;
  int status = 0;

  if (total < expr)
    total = expr;
  filtered = malloc((total - expr + 1) * sizeof(*filtered));
  synthetic = calloc((end > expr ? end - expr : 1) + 1, sizeof(*synthetic));
  if (!filtered || !synthetic) {
    free(filtered);
    free(synthetic);
    return -1;
  }

  for (size_t i = expr; i < total;) {
    const Token *tok = toks[i];
    if (i < end && tok->kind == TOKEN_PP_IDENTIFIER &&
        !strcmp(tok->spelling, "defined")) {
      const Token *operand = NULL;
      size_t step = 1;
      if (i + 1 < end && toks[i + 1]->kind == TOKEN_PP_IDENTIFIER) {
        operand = toks[i + 1];
        step = 2;
      } else if (i + 3 < end && pp_is_lparen_token(toks[i + 1]) &&
                 toks[i + 2]->kind == TOKEN_PP_IDENTIFIER &&
                 !strcmp(toks[i + 3]->spelling, ")")) {
        operand = toks[i + 2];
        step = 4;
      } else {
        status = pp_located_error(source, tok,
                                  "operator 'defined' requires an identifier");
        goto done;
      }
      {
        Token *syn = &synthetic[synth_count++];
        *syn = *tok;
        syn->kind = TOKEN_PP_NUMBER;
        syn->cclass = TOKEN_CLASS_NUMBER;
        syn->is_keyword = false;
        syn->spelling = (char *)((macro_table_find(lexer->pp_macros,
                                                   operand->spelling) != NULL ||
                                  pp_is_predefined_name(lexer, operand->spelling))
                                     ? "1"
                                     : "0");
        filtered[filtered_count++] = syn;
      }
      i += step;
      continue;
    }
    if (i < end && tok->kind == TOKEN_PP_IDENTIFIER &&
        (!strcmp(tok->spelling, "__has_include") ||
         !strcmp(tok->spelling, "__has_include_next"))) {
      int next = !strcmp(tok->spelling, "__has_include_next");
      size_t after = i + 2;
      char *filename = NULL;
      int angled = 0;
      int exists = 0;
      if (i + 2 >= end || !pp_is_lparen_token(toks[i + 1])) {
        status = pp_located_error(source, tok,
                                  "operator requires a parenthesized header");
        goto done;
      }
      status = parse_header_name(source, tok, toks, i + 2, end, &after,
                                 &filename, &angled);
      if (status != 0)
        goto done;
      if (after >= end || toks[after]->kind != TOKEN_PP_PUNCTUATOR ||
          strcmp(toks[after]->spelling, ")")) {
        free(filename);
        status = pp_located_error(source, tok,
                                  "expected ')' after header name");
        goto done;
      }
      exists = include_exists(lexer, source, filename, angled, next);
      free(filename);
      {
        Token *syn = &synthetic[synth_count++];
        *syn = *tok;
        syn->kind = TOKEN_PP_NUMBER;
        syn->cclass = TOKEN_CLASS_NUMBER;
        syn->is_keyword = false;
        syn->spelling = (char *)(exists ? "1" : "0");
        filtered[filtered_count++] = syn;
      }
      i = after + 1;
      continue;
    }
    filtered[filtered_count++] = toks[i++];
  }

  {
    size_t next = 0;
    int expanded_status = expand_range(lexer, filtered, 0, filtered_count, NULL,
                                       &expanded, &next, 0, NULL);
    if (expanded_status != 0) {
      status = expanded_status;
      goto done;
    }
  }

  {
    size_t eval_count = expanded.count;
    while (eval_count &&
           expanded.items[eval_count - 1]->kind == TOKEN_PP_NEWLINE)
      --eval_count;
    if (eval_count == 0) {
      status =
          pp_located_error(source, directive, "missing controlling expression");
      goto done;
    }
    status = ppexpr_eval(lexer, expanded.items, eval_count, result);
  }

done:
  free(filtered);
  free(synthetic);
  pp_token_list_destroy(&expanded);
  return status;
}

/*
 * The six conditional directives.  They are processed even inside skipped
 * groups so the nesting stays balanced (6.10.1p6); inside a dead group
 * only the nesting is tracked and no controlling expression is evaluated.
 */
static int conditional_process(Lexer *lexer, Source *source, Token **toks,
                               size_t end, size_t name_index) {
  const Token *directive = toks[name_index];
  const char *name = directive->spelling;

  if (!strcmp(name, "endif")) {
    if (cond_depth == 0)
      return pp_located_error(source, directive, "#endif without #if");
    if (name_index + 1 < end)
      return pp_located_error(source, toks[name_index + 1],
                              "extra tokens after #endif");
    --cond_depth;
    return 0;
  }

  if (!strcmp(name, "else")) {
    if (cond_depth == 0)
      return pp_located_error(source, directive, "#else without #if");
    CondLevel *level = &cond_stack[cond_depth - 1];
    if (level->in_else)
      return pp_located_error(source, directive, "duplicate #else");
    if (name_index + 1 < end)
      return pp_located_error(source, toks[name_index + 1],
                              "extra tokens after #else");
    level->in_else = true;
    level->active = !level->dead && !level->taken;
    level->taken = true;
    return 0;
  }

  if (!strcmp(name, "elif")) {
    if (cond_depth == 0)
      return pp_located_error(source, directive, "#elif without #if");
    CondLevel *level = &cond_stack[cond_depth - 1];
    if (level->in_else)
      return pp_located_error(source, directive, "#elif after #else");
    /* once an arm was taken, or the group is dead, the rest is skipped
       without evaluation (6.10.1p6) */
    if (level->dead || level->taken) {
      level->active = false;
      return 0;
    }
    long result = 0;
    int status = eval_condition(lexer, source, toks, name_index + 1, end,
                                directive, &result);
    if (status != 0)
      return status;
    level->active = result != 0;
    if (level->active)
      level->taken = true;
    return 0;
  }

  /* #if / #ifdef / #ifndef */
  if (cond_depth == COND_MAX)
    return pp_located_error(source, directive, "conditional nesting too deep");
  bool dead = cond_depth > 0 && !cond_stack[cond_depth - 1].active;

  /* a group inside a skipped one is not evaluated at all: only its
     nesting is tracked (6.10.1p6) */
  bool condition = false;
  if (!dead) {
    if (!strcmp(name, "if")) {
      long result = 0;
      int status = eval_condition(lexer, source, toks, name_index + 1, end,
                                  directive, &result);
      if (status != 0)
        return status;
      condition = result != 0;
    } else {
      if (name_index + 1 >= end)
        return pp_located_error(source, directive, "missing macro name");
      const Token *operand = toks[name_index + 1];
      if (operand->kind != TOKEN_PP_IDENTIFIER)
        return pp_located_error(source, operand, "invalid macro name");
      /* a predefined name has no table entry but counts as defined */
      bool defined =
          macro_table_find(lexer->pp_macros, operand->spelling) != NULL ||
          pp_is_predefined_name(lexer, operand->spelling);
      condition = !strcmp(name, "ifdef") ? defined : !defined;
    }
  }

  CondLevel *level = &cond_stack[cond_depth++];
  level->dead = dead;
  level->active = !dead && condition;
  level->taken = level->active;
  level->in_else = false;
  level->opener = directive;
  return 0;
}

/*
 * #error (6.10.4p3): the operand spellings are the diagnostic.
 */
static int handle_error(Source *source, Token **toks, size_t end, size_t i) {
  const Token *at = toks[i - 1];
  size_t size = sizeof "#error";
  for (size_t k = i; k < end; ++k)
    size += strlen(toks[k]->spelling) + 1;
  char *message = malloc(size);
  if (!message)
    return pp_located_error(source, at, "out of memory while handling #error");
  size_t used = 0;
  for (size_t k = i; k < end; ++k) {
    if (used)
      message[used++] = ' ';
    size_t length = strlen(toks[k]->spelling);
    memcpy(message + used, toks[k]->spelling, length);
    used += length;
  }
  if (!used)
    memcpy(message, "#error", sizeof "#error");
  else
    message[used] = '\0';
  /* source_error rather than pp_located_error: the spellings are data */
  int status = source_error(source, at->line, at->column, "%s", message);
  free(message);
  return status;
}

/*
 * #line digits ["file"] (6.10.4p4): the next logical line reports
 * `digits`, and the file name, when given, replaces the one diagnostics
 * report.  Both are per-Source state the driver reads while copying:
 * `line_delta` and the owned `line_name`, which source_destroy frees.
 * The Source `path` stays the borrowed opening name and is never
 * renamed, so other sources and #include resolution keep valid storage.
 */
static int handle_line(Lexer *lexer, Source *source, Token **toks, size_t end,
                       size_t i) {
  if (i >= end)
    return pp_located_error(source, toks[i - 1],
                            "missing line number in #line");

  const Token *digits = toks[i];
  if (digits->kind != TOKEN_PP_NUMBER)
    return pp_located_error(source, digits, "invalid line number in #line");
  unsigned long value = 0;
  for (const char *p = digits->spelling; *p; ++p) {
    if (*p < '0' || *p > '9' ||
        value > ((unsigned long)2147483647 - (unsigned long)(*p - '0')) / 10)
      return pp_located_error(source, digits, "invalid line number in #line");
    value = value * 10 + (unsigned long)(*p - '0');
  }
  if (value == 0)
    return pp_located_error(source, digits, "invalid line number in #line");
  ++i;

  if (i < end) {
    const Token *file = toks[i];
    if (file->kind != TOKEN_PP_STRING)
      return pp_located_error(source, file, "extra tokens in #line");
    ++i;
    if (i < end)
      return pp_located_error(source, toks[i], "extra tokens in #line");
    const char *spelling = file->spelling;
    size_t length = strlen(spelling);
    if (length < 2 || spelling[0] != '"' || spelling[length - 1] != '"')
      return pp_located_error(source, file, "invalid file name in #line");
    char *copy = malloc(length - 1);
    if (!copy)
      return pp_located_error(source, file,
                              "out of memory while handling #line");
    memcpy(copy, spelling + 1, length - 2);
    copy[length - 2] = '\0';
    free(source->line_name);
    source->line_name = copy;
  }

  /* the logical line after the directive reports `value`; the newline
     token of the directive line starts on its last physical line (its
     end already spills onto the following line) */
  int following = (end < lexer->pp_count) ? (int)toks[end]->line + 1
                                          : (int)toks[end - 1]->end_line + 1;
  source->line_delta = (int)value - following;
  return 0;
}

/* the predefined names are reserved (6.10.8p3); Task 3 registers them,
   and defined/#ifdef/#ifndef must see them as defined too */
bool pp_is_predefined_name(const Lexer *lexer, const char *name) {
  static const char *const names[] = {
      "__LINE__",
      "__FILE__",
      "__DATE__",
      "__TIME__",
      "__has_include",
      "__has_include_next",
      "__STDC__",
      "__STDC_VERSION__",
      "__STDC_HOSTED__",
      "__PTRDIFF_TYPE__",
      "__x86_64__",
      "__x86_64",
      "__amd64__",
      "__amd64",
      "__ATOMIC_RELAXED",
      "__ATOMIC_CONSUME",
      "__ATOMIC_ACQUIRE",
      "__ATOMIC_RELEASE",
      "__ATOMIC_ACQ_REL",
      "__ATOMIC_SEQ_CST",
      "__GCC_ATOMIC_BOOL_LOCK_FREE",
      "__GCC_ATOMIC_CHAR_LOCK_FREE",
      "__GCC_ATOMIC_CHAR16_T_LOCK_FREE",
      "__GCC_ATOMIC_CHAR32_T_LOCK_FREE",
      "__GCC_ATOMIC_WCHAR_T_LOCK_FREE",
      "__GCC_ATOMIC_SHORT_LOCK_FREE",
      "__GCC_ATOMIC_INT_LOCK_FREE",
      "__GCC_ATOMIC_LONG_LOCK_FREE",
      "__GCC_ATOMIC_LLONG_LOCK_FREE",
      "__GCC_ATOMIC_POINTER_LOCK_FREE",
      "__GCC_ATOMIC_TEST_AND_SET_TRUEVAL",
      "__FLT_RADIX__",
      "__FLT_MANT_DIG__",
      "__FLT_DIG__",
      "__FLT_MAX_EXP__",
      "__FLT_MAX_10_EXP__",
      "__DBL_MANT_DIG__",
      "__DBL_DIG__",
      "__DBL_MAX_EXP__",
      "__DBL_MAX_10_EXP__",
      "__LDBL_MANT_DIG__",
      "__LDBL_DIG__",
      "__LDBL_MAX_EXP__",
      "__LDBL_MAX_10_EXP__",
      "__CHAR_BIT__",
      "__SCHAR_MAX__",
      "__SHRT_MAX__",
      "__INT_MAX__",
      "__LONG_MAX__",
      "__SIZEOF_SHORT__",
      "__SIZEOF_INT__",
      "__SIZEOF_LONG__",
      "__SIZEOF_LONG_LONG__",
      "__SIZEOF_POINTER__",
      "__SIZEOF_FLOAT__",
      "__SIZEOF_DOUBLE__",
      "__SIZEOF_LONG_DOUBLE__",
      "__SIZEOF_SIZE_T__",
      "__SIZEOF_PTRDIFF_T__",
      "__SIZEOF_WCHAR_T__",
      "__FLT_MAX__",
      "__FLT_MIN__",
      "__FLT_EPSILON__",
      "__DBL_MAX__",
      "__DBL_MIN__",
      "__DBL_EPSILON__",
      "__LDBL_MAX__",
      "__LDBL_MIN__",
      "__LDBL_EPSILON__",
  };
  static const char *const linux_names[] = {
      "__linux__", "__linux", "__unix__", "__unix",
      "__ELF__",   "__LP64__", "_LP64",
  };
  static const char *const win_names[] = {
      "__WIN32__", "__WIN64__", "_WIN32", "_WIN64", "_M_X64",
      "__MINGW32__", "__MINGW64__",
  };
  const char *const *flavor = NULL;
  size_t flavor_count = 0;

  for (size_t k = 0; k < sizeof names / sizeof names[0]; ++k)
    if (!strcmp(names[k], name))
      return true;
  if (config_windows_target(lexer ? lexer->config : NULL)) {
    flavor = win_names;
    flavor_count = sizeof win_names / sizeof win_names[0];
  } else {
    flavor = linux_names;
    flavor_count = sizeof linux_names / sizeof linux_names[0];
  }
  for (size_t k = 0; k < flavor_count; ++k)
    if (!strcmp(flavor[k], name))
      return true;
  return false;
}

static bool is_conditional_name(const char *name) {
  return !strcmp(name, "if") || !strcmp(name, "ifdef") ||
         !strcmp(name, "ifndef") || !strcmp(name, "elif") ||
         !strcmp(name, "else") || !strcmp(name, "endif");
}

/*
 * #include and #include_next (6.10.2 plus the GCC extension): a quoted
 * operand names a header next to the including file, an <...> operand
 * names a system header.  The operand goes to include_process, which
 * records the preprocessed header stream; the newline of the directive
 * line is marked with the header Source so the splice pass (include.c)
 * finds its place in the enclosing stream.
 */
static int handle_include(Lexer *lexer, Source *source, Token **toks,
                          size_t end, size_t i, int next) {
  const Token *directive = toks[i - 1];
  char *filename = NULL;
  size_t after = 0;
  int angled = 0;
  int status;

  if (i >= end)
    return pp_located_error(source, directive, "missing include file name");

  status = parse_header_name(source, directive, toks, i, end, &after,
                             &filename, &angled);
  if (status != 0)
    return status;
  if (after < end) {
    free(filename);
    return pp_located_error(source, toks[after],
                            next ? "extra tokens after #include_next"
                                 : "extra tokens after #include");
  }
  status = next
               ? include_next_process(lexer, source, directive, filename,
                                      angled)
               : include_process(lexer, source, directive, filename, angled);
  free(filename);
  if (status != 0)
    return status;

  /* the newline of the directive line is the only token of this line
     copied to the enclosing stream; mark it with the header Source */
  if (end < lexer->pp_count && lexer->pending)
    toks[end]->origin = lexer->pending->marker;
  return 0;
}

int directive_handle(Lexer *lexer, Source *source, Token **toks, size_t begin,
                     size_t end) {
  size_t i = begin + 1;
  if (i >= end)
    return 0; /* the null directive (6.10.7) */

  const Token *directive = toks[i];
  const char *name =
      directive->kind == TOKEN_PP_IDENTIFIER ? directive->spelling : NULL;

  /* conditionals are processed even inside skipped groups (6.10.1p6) */
  if (name && is_conditional_name(name))
    return conditional_process(lexer, source, toks, end, i);

  /* everything else in a skipped group is dropped silently; #pragma is
     accepted and ignored there too (6.10.6) */
  if (!conditional_active())
    return 0;

  if (!name)
    return pp_located_error(source, directive, "unsupported directive");
  if (!strcmp(name, "pragma")) {
    if (i + 1 < end && toks[i + 1]->kind == TOKEN_PP_IDENTIFIER &&
        !strcmp(toks[i + 1]->spelling, "once"))
      source->pragma_once = 1;
    return 0;
  }
  if (!strcmp(name, "error"))
    return handle_error(source, toks, end, i + 1);
  if (!strcmp(name, "line"))
    return handle_line(lexer, source, toks, end, i + 1);
  if (!strcmp(name, "include"))
    return handle_include(lexer, source, toks, end, i + 1, 0);
  if (!strcmp(name, "include_next"))
    return handle_include(lexer, source, toks, end, i + 1, 1);

  int defining = !strcmp(name, "define");
  if (!defining && strcmp(name, "undef"))
    return pp_located_error(source, directive, "unsupported directive");

  ++i;
  if (i >= end)
    return pp_located_error(source, directive, "missing macro name");
  const Token *subject = toks[i];
  if (subject->kind != TOKEN_PP_IDENTIFIER)
    return pp_located_error(source, subject, "invalid macro name");
  ++i;

  /* the predefined names cannot be redefined or undefined (6.10.8p3) */
  if (pp_is_predefined_name(lexer, subject->spelling))
    return pp_located_error(source, subject,
                            "cannot define or undef a predefined macro");

  if (!defining) {
    macro_table_remove(lexer->pp_macros, subject->spelling);
    return 0;
  }
  return handle_define(lexer, source, toks, end, subject, i);
}
