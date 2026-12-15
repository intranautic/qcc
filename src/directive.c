/*
 * Directive dispatch (C99 6.10): the #define/#undef/null handling moved
 * from preprocess.c, now also parsing function-like definitions
 * (6.10.3p9): name(params) with no space before the '('.
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/preprocess.h"

/* the replacement lists must agree token for token (6.10.3p2) */
static bool same_replacement(const Macro* macro, Token** toks, size_t count) {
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
static bool same_definition(const Macro* macro, char* const* params,
  size_t param_count, Token** toks, size_t count) {
  if (params) {
    if (macro->kind != MACRO_FUNCTION || macro->param_count != param_count)
      return false;
    for (size_t p = 0; p < param_count; ++p)
      if (strcmp(macro->params[p], params[p]))
        return false;
  } else if (macro->kind != MACRO_OBJECT) {
    return false;
  }
  return same_replacement(macro, toks, count);
}

static bool is_parameter_name(char* const* params, size_t count,
  const Token* tok) {
  if (tok->kind != TOKEN_PP_IDENTIFIER)
    return false;
  for (size_t p = 0; p < count; ++p)
    if (!strcmp(params[p], tok->spelling))
      return true;
  return false;
}

/* own copy of `spelling` appended to the parameter array; -1 when out of
   memory */
static int params_push(char*** params, size_t* count, size_t* capacity,
  const char* spelling) {
  if (*count == *capacity) {
    size_t capacity_grown = *capacity ? *capacity * 2 : 4;
    char** grown = realloc(*params, capacity_grown * sizeof(char*));
    if (!grown)
      return -1;
    *params = grown;
    *capacity = capacity_grown;
  }
  size_t size = strlen(spelling) + 1;
  char* copy = malloc(size);
  if (!copy)
    return -1;
  memcpy(copy, spelling, size);
  (*params)[(*count)++] = copy;
  return 0;
}

static void params_destroy(char** params, size_t count) {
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
static int parse_parameters(Source* source, Token** toks, size_t end,
  size_t* i, char*** params_out, size_t* param_count_out) {
  char** params = NULL;
  size_t count = 0;
  size_t capacity = 0;
  int status = 0;

  /* step past the '(' the caller stopped at */
  *i += 1;

  /* the empty parameter list (6.10.3p10: F() takes no arguments) */
  if (*i < end && toks[*i]->kind == TOKEN_PP_PUNCTUATOR
    && !strcmp(toks[*i]->spelling, ")")) {
    *i += 1;
    *params_out = NULL;
    *param_count_out = 0;
    return 0;
  }

  for (;;) {
    if (*i >= end) {
      status = pp_located_error(source, toks[*i - 1],
        "missing ')' in macro parameter list");
      goto done;
    }
    const Token* tok = toks[*i];
    if (tok->kind == TOKEN_PP_PUNCTUATOR && !strcmp(tok->spelling, "...")) {
      status = pp_located_error(source, tok,
        "unsupported variadic parameter list");
      goto done;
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
    if (toks[*i]->kind == TOKEN_PP_PUNCTUATOR
      && !strcmp(toks[*i]->spelling, ")")) {
      *i += 1;
      break;
    }
    if (toks[*i]->kind == TOKEN_PP_PUNCTUATOR
      && !strcmp(toks[*i]->spelling, ",")) {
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
  return 0;
}

/*
 * Check the replacement list of a function-like definition once here:
 * # must stringize a parameter (6.10.3.2p1) and ## must sit between two
 * tokens (6.10.3.3p1).  Returns 0, a positive status, never -1.
 */
static int check_replacement(Source* source, char* const* params,
  size_t param_count, Token** toks, size_t count) {
  for (size_t k = 0; k < count; ++k) {
    const Token* t = toks[k];
    if (pp_is_hash_token(t)) {
      if (k + 1 >= count || !is_parameter_name(params, param_count, toks[k + 1]))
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
static int handle_define(Lexer* lexer, Source* source, Token** toks,
  size_t end, const Token* name, size_t i) {
  if (i < end && pp_is_lparen_token(toks[i]) && !toks[i]->leading_space) {
    char** params = NULL;
    size_t param_count = 0;
    int status = parse_parameters(source, toks, end, &i, &params,
      &param_count);
    if (status != 0)
      return status;

    size_t count = end - i;
    status = check_replacement(source, params, param_count, toks + i, count);
    if (status != 0) {
      params_destroy(params, param_count);
      return status;
    }

    Macro* existing = macro_table_find(lexer->pp_macros, name->spelling);
    if (existing) {
      if (!same_definition(existing, params, param_count, toks + i, count)) {
        params_destroy(params, param_count);
        return pp_located_error(source, name,
          "macro redefined with a different replacement list");
      }
      params_destroy(params, param_count);
      return 0;
    }

    Macro* macro = macro_create_function(name->spelling, params, param_count,
      toks + i, count);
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
  Macro* existing = macro_table_find(lexer->pp_macros, name->spelling);
  if (existing) {
    if (!same_definition(existing, NULL, 0, toks + i, count))
      return pp_located_error(source, name,
        "macro redefined with a different replacement list");
    return 0;
  }
  Macro* macro = macro_create_object(name->spelling, toks + i, count);
  if (!macro)
    return pp_located_error(source, name, "out of memory while defining a macro");
  if (macro_table_insert(lexer->pp_macros, macro) != 0) {
    macro_destroy(macro);
    return pp_located_error(source, name, "out of memory while defining a macro");
  }
  return 0;
}

int directive_handle(Lexer* lexer, Source* source, Token** toks, size_t begin,
  size_t end) {
  size_t i = begin + 1;
  if (i >= end)
    return 0; /* the null directive (6.10.7) */

  const Token* directive = toks[i];
  if (directive->kind != TOKEN_PP_IDENTIFIER)
    return pp_located_error(source, directive, "unsupported directive");
  int defining = !strcmp(directive->spelling, "define");
  if (!defining && strcmp(directive->spelling, "undef"))
    return pp_located_error(source, directive, "unsupported directive");

  ++i;
  if (i >= end)
    return pp_located_error(source, directive, "missing macro name");
  const Token* name = toks[i];
  if (name->kind != TOKEN_PP_IDENTIFIER)
    return pp_located_error(source, name, "invalid macro name");
  ++i;

  if (!defining) {
    macro_table_remove(lexer->pp_macros, name->spelling);
    return 0;
  }
  return handle_define(lexer, source, toks, end, name, i);
}
