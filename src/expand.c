/*
 * Macro expansion (C99 6.10.3): the pass-1 object-macro engine raised to
 * full function-like invocations.  Arguments are collected across logical
 * lines, prescanned unless they are operands of # or ##, substituted, and
 * the result is rescanned with the invoking name disabled so recursion
 * terminates (6.10.3.4).
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "qcc/preprocess.h"

/* nesting bound for replacement-list rescans; crossing it is a located
   error rather than unbounded recursion (distinct names never hide) */
#define EXPANSION_DEPTH_MAX 512u

int pp_token_list_push(PpTokenList *list, Token *token) {
  if (!list || !token)
    return -1;
  if (list->count == list->capacity) {
    size_t capacity = list->capacity ? list->capacity * 2 : 64;
    Token **grown = realloc(list->items, capacity * sizeof(Token *));
    if (!grown)
      return -1;
    list->items = grown;
    list->capacity = capacity;
  }
  list->items[list->count++] = token;
  return 0;
}

void pp_token_list_destroy(PpTokenList *list) {
  if (!list)
    return;
  for (size_t i = 0; i < list->count; ++i)
    token_destroy(list->items[i]);
  free(list->items);
  list->items = NULL;
  list->count = 0;
  list->capacity = 0;
}

bool pp_hide_set_contains(const PpHideSet *set, const char *name) {
  for (const PpHideSet *at = set; at; at = at->next)
    if (!strcmp(at->name, name))
      return true;
  return false;
}

bool pp_is_hash_token(const Token *token) {
  return token->kind == TOKEN_PP_PUNCTUATOR &&
         (!strcmp(token->spelling, "#") || !strcmp(token->spelling, "%:"));
}

bool pp_is_lparen_token(const Token *token) {
  return token->kind == TOKEN_PP_PUNCTUATOR && !strcmp(token->spelling, "(");
}

bool pp_is_paste_token(const Token *token) {
  return token->kind == TOKEN_PP_PUNCTUATOR &&
         (!strcmp(token->spelling, "##") || !strcmp(token->spelling, "%:%:"));
}

int pp_located_error(Source *source, const Token *at, const char *message) {
  /* a token of a spliced header reports against its own file */
  if (at && at->origin)
    source = at->origin;
  return source_error(source, at->line, at->column, "%s", message);
}

/* deep copy of `tok` appended to `out`; -1 when out of memory */
static int push_copy(PpTokenList *out, const Token *tok) {
  Token *copy = macro_token_clone(tok);
  if (!copy)
    return -1;
  if (pp_token_list_push(out, copy) != 0) {
    token_destroy(copy);
    return -1;
  }
  return 0;
}

/*
 * Report every produced token at the use site of the macro invocation
 * (6.10.3.4): the expanded spelling replaces the invocation, so its
 * location is the one the reader sees.
 */
static void rewrite_use_site(Token **items, size_t first, size_t after,
                             const Token *at) {
  for (size_t k = first; k < after; ++k) {
    Token *produced = items[k];
    produced->phys_start = at->phys_start;
    produced->phys_end = at->phys_end;
    produced->line = at->line;
    produced->column = at->column;
    produced->end_line = at->end_line;
    produced->end_column = at->end_column;
    /* produced tokens keep the use site's provenance: diagnostics on
       them must name the file that spelled them */
    produced->origin = at->origin;
    produced->leading_space = false;
    produced->line_start = false;
  }
  if (after > first)
    items[first]->leading_space = at->leading_space;
}

/*
 * Dynamic expansions for the predefined names of 6.10.8, consulted only
 * after the macro table misses: directive.c already refuses to let them
 * be defined or undefined, so a plain identifier reaching this point and
 * spelling one of these names always expands here.  The value reports at
 * the use site through rewrite_use_site, like an object-like macro.
 * Returns 1 when an expansion token was appended, 0 when `at` spells no
 * predefined name, -1 when out of memory.
 */
static int predefined_push(Lexer *lexer, PpTokenList *out, const Token *at,
                           const Token *use) {
  const char *name = at->spelling;
  int windows = config_windows_target(lexer->config);
  char text[32];
  Token *tok = NULL;

  if (windows &&
      (!strcmp(name, "__cdecl") || !strcmp(name, "__stdcall") ||
       !strcmp(name, "__fastcall") || !strcmp(name, "__thiscall") ||
       !strcmp(name, "__vectorcall") || !strcmp(name, "__clrcall") ||
       !strcmp(name, "__w64"))) {
    /* x64 has a single calling convention; treat MSVC markers as no-ops */
    return 1;
  } else if (windows &&
             (!strcmp(name, "__forceinline") ||
              !strcmp(name, "__inline") || !strcmp(name, "__inline__"))) {
    tok = token_create_pp(TOKEN_PP_IDENTIFIER, "inline", 6);
  } else if (windows &&
             (!strcmp(name, "__restrict") || !strcmp(name, "__restrict__"))) {
    tok = token_create_pp(TOKEN_PP_IDENTIFIER, "restrict", 8);
  } else if (!strcmp(name, "__LINE__")) {
    /* the spelling reports the presumed line (6.10.4): the #line delta
       of the file applies to __LINE__ itself, while the driver adjusts
       the result token's line fields separately.  Inside a macro
       replacement the value comes from the use site (the invocation
       token), not the definition site. */
    const Token *ref = use ? use : at;
    int presumed = ref->line + (ref->origin ? ref->origin->line_delta : 0);
    snprintf(text, sizeof text, "%d", presumed);
    tok = token_create_pp(TOKEN_PP_NUMBER, text, strlen(text));
  } else if (!strcmp(name, "__PTRDIFF_TYPE__")) {
    tok = token_create_pp(TOKEN_PP_IDENTIFIER, "long", 4);
  } else if (!strcmp(name, "__STDC__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (!strcmp(name, "__STDC_VERSION__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "199901L", 8);
  } else if (!strcmp(name, "__ATOMIC_RELAXED")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "0", 1);
  } else if (!strcmp(name, "__ATOMIC_CONSUME")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (!strcmp(name, "__ATOMIC_ACQUIRE")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2", 1);
  } else if (!strcmp(name, "__ATOMIC_RELEASE")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "3", 1);
  } else if (!strcmp(name, "__ATOMIC_ACQ_REL")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "4", 1);
  } else if (!strcmp(name, "__ATOMIC_SEQ_CST")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "5", 1);
  } else if (!strcmp(name, "__GCC_ATOMIC_TEST_AND_SET_TRUEVAL")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (!strncmp(name, "__GCC_ATOMIC_", 13)) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2", 1);
  } else if (!strcmp(name, "__FLT_RADIX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2", 1);
  } else if (!strcmp(name, "__FLT_MANT_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "24", 2);
  } else if (!strcmp(name, "__FLT_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "6", 1);
  } else if (!strcmp(name, "__FLT_MAX_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "128", 3);
  } else if (!strcmp(name, "__FLT_MAX_10_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "38", 2);
  } else if (!strcmp(name, "__DBL_MANT_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "53", 2);
  } else if (!strcmp(name, "__DBL_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "15", 2);
  } else if (!strcmp(name, "__DBL_MAX_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1024", 4);
  } else if (!strcmp(name, "__DBL_MAX_10_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "308", 3);
  } else if (!strcmp(name, "__LDBL_MANT_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "64", 2);
  } else if (!strcmp(name, "__LDBL_DIG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "18", 2);
  } else if (!strcmp(name, "__LDBL_MAX_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "16384", 5);
  } else if (!strcmp(name, "__LDBL_MAX_10_EXP__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "4932", 4);
  } else if (!strcmp(name, "__CHAR_BIT__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SCHAR_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "127", 3);
  } else if (!strcmp(name, "__SHRT_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "32767", 5);
  } else if (!strcmp(name, "__INT_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2147483647", 10);
  } else if (!strcmp(name, "__LONG_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER,
                          windows ? "2147483647" : "9223372036854775807L",
                          windows ? 10 : 20);
  } else if (!strcmp(name, "__SIZEOF_SHORT__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2", 1);
  } else if (!strcmp(name, "__SIZEOF_INT__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "4", 1);
  } else if (!strcmp(name, "__SIZEOF_LONG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, windows ? "4" : "8", 1);
  } else if (!strcmp(name, "__SIZEOF_LONG_LONG__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SIZEOF_POINTER__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SIZEOF_FLOAT__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "4", 1);
  } else if (!strcmp(name, "__SIZEOF_DOUBLE__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SIZEOF_LONG_DOUBLE__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "16", 2);
  } else if (!strcmp(name, "__SIZEOF_SIZE_T__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SIZEOF_PTRDIFF_T__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "8", 1);
  } else if (!strcmp(name, "__SIZEOF_WCHAR_T__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "4", 1);
  } else if (!strcmp(name, "__FLT_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "3.40282346638528859812e+38F", 27);
  } else if (!strcmp(name, "__FLT_MIN__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1.17549435082228750797e-38F", 27);
  } else if (!strcmp(name, "__FLT_EPSILON__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1.19209289550781250000e-7F", 26);
  } else if (!strcmp(name, "__DBL_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1.79769313486231570815e+308", 27);
  } else if (!strcmp(name, "__DBL_MIN__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2.22507385850720138309e-308", 27);
  } else if (!strcmp(name, "__DBL_EPSILON__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "2.22044604925031308085e-16", 26);
  } else if (!strcmp(name, "__LDBL_MAX__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1.18973149535723176502e+4932L", 29);
  } else if (!strcmp(name, "__LDBL_MIN__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "3.36210314311209350626e-4932L", 29);
  } else if (!strcmp(name, "__LDBL_EPSILON__")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1.08420217248550443401e-19L", 27);
  } else if (!strcmp(name, "__STDC_HOSTED__") || !strcmp(name, "__x86_64__") ||
             !strcmp(name, "__x86_64") || !strcmp(name, "__amd64__") ||
             !strcmp(name, "__amd64")) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (windows &&
             (!strcmp(name, "__WIN32__") || !strcmp(name, "__WIN64__") ||
              !strcmp(name, "_WIN32") || !strcmp(name, "_WIN64") ||
              !strcmp(name, "_M_X64") || !strcmp(name, "__MINGW32__") ||
              !strcmp(name, "__MINGW64__"))) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (!windows &&
             (!strcmp(name, "__linux__") || !strcmp(name, "__linux") ||
              !strcmp(name, "__unix__") || !strcmp(name, "__unix") ||
              !strcmp(name, "__ELF__") || !strcmp(name, "__LP64__") ||
              !strcmp(name, "_LP64"))) {
    tok = token_create_pp(TOKEN_PP_NUMBER, "1", 1);
  } else if (!strcmp(name, "__FILE__")) {
    /* a token of a spliced header names its own file (6.10.8); a #line
       rename is the presumed file (6.10.4p3); inside a macro replacement
       the value comes from the use site */
    const Token *ref = use ? use : at;
    const Source *home = ref->origin ? ref->origin : lexer->pp_source;
    const char *path =
        home ? (home->line_name ? home->line_name : home->path) : "";
    size_t n = strlen(path);
    char *quoted = malloc(2 * n + 3);
    if (!quoted)
      return -1;
    quoted[0] = '"';
    size_t w = 1;
    for (size_t r = 0; r < n; ++r) {
      if (path[r] == '"' || path[r] == '\\')
        quoted[w++] = '\\';
      quoted[w++] = path[r];
    }
    quoted[w++] = '"';
    quoted[w] = '\0';
    tok = token_create_pp(TOKEN_PP_STRING, quoted, w);
    free(quoted);
  } else if (!strcmp(name, "__DATE__")) {
    time_t now = time(NULL);
    const struct tm *cal = localtime(&now);
    if (!cal)
      return -1;
    /* "Mmm dd yyyy" with the day space-padded, as asctime produces it */
    text[0] = '"';
    strftime(text + 1, sizeof text - 3, "%b %e %Y", cal);
    strcat(text, "\"");
    tok = token_create_pp(TOKEN_PP_STRING, text, strlen(text));
  } else if (!strcmp(name, "__TIME__")) {
    time_t now = time(NULL);
    const struct tm *cal = localtime(&now);
    if (!cal)
      return -1;
    text[0] = '"';
    strftime(text + 1, sizeof text - 3, "%H:%M:%S", cal);
    strcat(text, "\"");
    tok = token_create_pp(TOKEN_PP_STRING, text, strlen(text));
  } else {
    return 0;
  }

  if (!tok)
    return -1;
  /* a predefined value keeps the use site's provenance */
  tok->origin = at->origin;
  if (pp_token_list_push(out, tok) != 0) {
    token_destroy(tok);
    return -1;
  }
  return 1;
}

/* index of the parameter spelled by `tok`, false when there is none */
static bool macro_param_index(const Macro *macro, const Token *tok,
                              size_t *out_index) {
  if (tok->kind != TOKEN_PP_IDENTIFIER)
    return false;
  if (macro->is_variadic && !strcmp(tok->spelling, "__VA_ARGS__")) {
    *out_index = macro->param_count;
    return true;
  }
  if (!macro->params)
    return false;
  for (size_t p = 0; p < macro->param_count; ++p)
    if (!strcmp(macro->params[p], tok->spelling)) {
      *out_index = p;
      return true;
    }
  return false;
}

/*
 * The spelling of a stringized argument (C99 6.10.3.2): the raw argument
 * tokens joined with one space per interior gap, quotes and backslashes
 * escaped, wrapped in quotes.  Leading and trailing white space is absent
 * from the spelling because only interior gaps are inserted.
 */
static Token *stringize_argument(const PpTokenList *arg, const Token *hash) {
  size_t size = 3; /* both delimiting quotes and the terminator */
  for (size_t k = 0; k < arg->count; ++k) {
    const char *spelling = arg->items[k]->spelling;
    if (k > 0 && arg->items[k]->leading_space)
      size += 1;
    for (size_t j = 0; spelling[j]; ++j)
      size += (spelling[j] == '"' || spelling[j] == '\\') ? 2 : 1;
  }

  char *buffer = malloc(size);
  if (!buffer)
    return NULL;
  size_t at = 0;
  buffer[at++] = '"';
  for (size_t k = 0; k < arg->count; ++k) {
    const char *spelling = arg->items[k]->spelling;
    if (k > 0 && arg->items[k]->leading_space)
      buffer[at++] = ' ';
    for (size_t j = 0; spelling[j]; ++j) {
      if (spelling[j] == '"' || spelling[j] == '\\')
        buffer[at++] = '\\';
      buffer[at++] = spelling[j];
    }
  }
  buffer[at++] = '"';
  buffer[at] = '\0';

  Token *string = token_create_pp(TOKEN_PP_STRING, buffer, at);
  free(buffer);
  if (!string)
    return NULL;
  string->phys_start = hash->phys_start;
  string->phys_end = hash->phys_end;
  string->line = hash->line;
  string->column = hash->column;
  string->end_line = hash->end_line;
  string->end_column = hash->end_column;
  string->leading_space = hash->leading_space;
  string->line_start = hash->line_start;
  string->origin = hash->origin;
  return string;
}

/* the pasted spelling as a fresh token carrying the left operand's flags */
static Token *paste_token(const Token *left, const char *combined,
                          size_t length, int kind) {
  Token *pasted = token_create_pp(kind, combined, length);
  if (!pasted)
    return NULL;
  pasted->phys_start = left->phys_start;
  pasted->phys_end = left->phys_end;
  pasted->line = left->line;
  pasted->column = left->column;
  pasted->end_line = left->end_line;
  pasted->end_column = left->end_column;
  pasted->leading_space = left->leading_space;
  pasted->line_start = left->line_start;
  pasted->origin = left->origin;
  return pasted;
}

/* append one owned argument list to the array; -1 when out of memory */
static int args_push(PpTokenList **args, size_t *count, size_t *capacity,
                     PpTokenList *arg) {
  if (*count == *capacity) {
    size_t capacity_grown = *capacity ? *capacity * 2 : 4;
    PpTokenList *grown = realloc(*args, capacity_grown * sizeof(PpTokenList));
    if (!grown)
      return -1;
    *args = grown;
    *capacity = capacity_grown;
  }
  (*args)[(*count)++] = *arg;
  arg->items = NULL;
  arg->count = 0;
  arg->capacity = 0;
  return 0;
}

static void args_destroy(PpTokenList *args, size_t count) {
  for (size_t i = 0; i < count; ++i)
    pp_token_list_destroy(&args[i]);
  free(args);
}

/*
 * Collect the arguments of an invocation whose macro name is `name` and
 * whose '(' sits at toks[lparen_index] (C99 6.10.3p10): tokens up to the
 * matching ')' across logical lines, with commas at paren depth one
 * separating arguments and newline tokens acting as white space.  On
 * success `*args` receives `*arg_count` owned lists and `*after` the index
 * just past the ')'.  Returns 0, a positive status after a located
 * diagnostic, -1 when out of memory.
 */
static int collect_arguments(Source *source, Token **toks, size_t count,
                             const Token *name, size_t lparen_index,
                             size_t *after, PpTokenList **args_out,
                             size_t *arg_count_out) {
  PpTokenList *collected = NULL;
  size_t collected_count = 0;
  size_t collected_capacity = 0;
  PpTokenList current = {NULL, 0, 0};
  size_t depth = 1;
  bool space = false;
  int status = 0;

  for (size_t i = lparen_index + 1; i < count; ++i) {
    const Token *tok = toks[i];
    if (tok->kind == TOKEN_PP_NEWLINE) {
      space = true;
      continue;
    }
    if (tok->kind == TOKEN_PP_PUNCTUATOR && !strcmp(tok->spelling, "(")) {
      ++depth;
    } else if (tok->kind == TOKEN_PP_PUNCTUATOR &&
               !strcmp(tok->spelling, ")")) {
      --depth;
      if (depth == 0) {
        if (args_push(&collected, &collected_count, &collected_capacity,
                      &current) != 0)
          goto out_of_memory;
        *after = i + 1;
        *args_out = collected;
        *arg_count_out = collected_count;
        return 0;
      }
    } else if (depth == 1 && tok->kind == TOKEN_PP_PUNCTUATOR &&
               !strcmp(tok->spelling, ",")) {
      if (args_push(&collected, &collected_count, &collected_capacity,
                    &current) != 0)
        goto out_of_memory;
      continue;
    }
    {
      Token *copy = macro_token_clone(tok);
      if (!copy)
        goto out_of_memory;
      if (space)
        copy->leading_space = true;
      if (pp_token_list_push(&current, copy) != 0) {
        token_destroy(copy);
        goto out_of_memory;
      }
    }
    space = false;
  }

  status = pp_located_error(source, name, "unterminated macro invocation");
  pp_token_list_destroy(&current);
  args_destroy(collected, collected_count);
  return status;

out_of_memory:
  pp_token_list_destroy(&current);
  args_destroy(collected, collected_count);
  return -1;
}

/*
 * Push a copy of a replacement-list token primed with the invocation use
 * site (C99 6.10.3.4): tokens copied out of a replacement list keep the
 * definition position, but anything that consumes them before the use-site
 * rewrite — the argument collection of a nested invocation, a predefined
 * name inside a nested argument — must see the use site.  Physical offsets
 * stay as copied; rewrite_use_site fixes them on the produced tokens.
 */
static int push_primed_copy(PpTokenList *list, const Token *t,
                            const Token *use) {
  if (push_copy(list, t) != 0)
    return -1;
  if (use) {
    Token *copy = list->items[list->count - 1];
    copy->line = use->line;
    copy->column = use->column;
    copy->end_line = use->end_line;
    copy->end_column = use->end_column;
    copy->origin = use->origin;
  }
  return 0;
}

/*
 * Substitute the arguments into the replacement list (C99 6.10.3.1-3):
 * # stringizes the raw spelling, ## pastes raw spellings (an empty side is
 * deleted), and every other parameter carries the fully prescanned
 * argument.  Replacement tokens other than parameters are pushed primed
 * with the use site so nested invocations see it in their arguments.
 * Returns 0, a positive status after a located diagnostic, -1 when out of
 * memory.
 */
static int substitute_invocation(Lexer *lexer, const Macro *macro,
                                 PpTokenList *raw_args, PpTokenList *expanded,
                                 PpTokenList *subst, const Token *use) {
  Source *source = lexer->pp_source;
  Token **rep = macro->replacement;
  size_t rcount = macro->count;
  size_t k = 0;
  /* the token before a ## was an empty argument (6.10.3.3): it leaves a
     placemarker that deletes the paste instead of pasting onto it */
  bool left_placemarker = false;

  while (k < rcount) {
    const Token *t = rep[k];
    size_t p;

    if (pp_is_hash_token(t) && k + 1 < rcount &&
        macro_param_index(macro, rep[k + 1], &p)) {
      Token *string = stringize_argument(&raw_args[p], t);
      if (!string)
        return -1;
      if (pp_token_list_push(subst, string) != 0) {
        token_destroy(string);
        return -1;
      }
      left_placemarker = false;
      k += 2;
      continue;
    }

    if (pp_is_paste_token(t)) {
      /* a paste never sits at an edge of a function-like replacement
         list: that is diagnosed when the macro is defined */
      const Token *right = rep[k + 1];
      PpTokenList *right_arg = NULL;
      const char *right_spelling;
      if (macro_param_index(macro, right, &p)) {
        right_arg = &raw_args[p];
        if (right_arg->count == 0) {
          /* an empty argument is deleted together with the ##; if the
             left operand was a placemarker too, the result of
             placemarker ## placemarker stays a placemarker (6.10.3.3) */
          k += 2;
          continue;
        }
        right_spelling = right_arg->items[0]->spelling;
      } else {
        right_spelling = right->spelling;
      }

      if (left_placemarker || subst->count == 0) {
        /* the left operand was an empty argument (or nothing was
           substituted yet): its placemarker deletes the paste and only
           the right operand remains */
        if (right_arg) {
          for (size_t m = 0; m < right_arg->count; ++m)
            if (push_copy(subst, right_arg->items[m]) != 0)
              return -1;
        } else if (push_copy(subst, right) != 0) {
          return -1;
        }
        left_placemarker = false;
        k += 2;
        continue;
      }

      Token *left = subst->items[subst->count - 1];
      size_t left_length = strlen(left->spelling);
      size_t right_length = strlen(right_spelling);
      char *combined = malloc(left_length + right_length + 1);
      if (!combined)
        return -1;
      memcpy(combined, left->spelling, left_length);
      memcpy(combined + left_length, right_spelling, right_length);
      combined[left_length + right_length] = '\0';

      int kind = TOKEN_PP_OTHER;
      bool single =
          lexer_pp_single_token(combined, left_length + right_length, &kind);
      if (!single) {
        int status = pp_located_error(
            source, t, "macro paste does not form a valid preprocessing token");
        free(combined);
        return status;
      }
      Token *pasted =
          paste_token(left, combined, left_length + right_length, kind);
      free(combined);
      if (!pasted)
        return -1;
      token_destroy(left);
      subst->items[subst->count - 1] = pasted;

      if (right_arg)
        for (size_t m = 1; m < right_arg->count; ++m)
          if (push_copy(subst, right_arg->items[m]) != 0)
            return -1;
      left_placemarker = false;
      k += 2;
      continue;
    }

    if (macro_param_index(macro, t, &p)) {
      /* a parameter followed by ## carries its raw spelling, every other
         occurrence the fully prescanned argument (6.10.3.1) */
      if (k + 1 < rcount && pp_is_paste_token(rep[k + 1])) {
        if (raw_args[p].count == 0) {
          /* the empty argument is the placemarker before the ## */
          left_placemarker = true;
          ++k;
          continue;
        }
        for (size_t m = 0; m < raw_args[p].count; ++m)
          if (push_copy(subst, raw_args[p].items[m]) != 0)
            return -1;
      } else {
        for (size_t m = 0; m < expanded[p].count; ++m)
          if (push_copy(subst, expanded[p].items[m]) != 0)
            return -1;
      }
      left_placemarker = false;
      ++k;
      continue;
    }

    if (push_primed_copy(subst, t, use) != 0)
      return -1;
    left_placemarker = false;
    ++k;
  }
  return 0;
}

/*
 * Expand one function-like invocation whose macro name is `name` and whose
 * '(' sits at toks[lparen_index] (C99 6.10.3): collect the arguments,
 * prescan the ones substituted plainly, substitute, rescan the result with
 * the invoking name disabled, and rewrite the produced tokens to the use
 * site.  `*next_index` receives the index just past the ')'.  Returns 0,
 * a positive status after a located diagnostic, -1 when out of memory.
 */
static int expand_function_invocation(Lexer *lexer, const Macro *macro,
                                      const Token *name, Token **toks,
                                      size_t count, size_t lparen_index,
                                      const PpHideSet *set, unsigned depth,
                                      PpTokenList *out, size_t *next_index,
                                      const Token *use) {
  Source *source = lexer->pp_source;
  PpTokenList *raw_args = NULL;
  size_t raw_arg_count = 0;
  size_t after = 0;
  PpTokenList *expanded = NULL;
  bool *plain = NULL;
  PpTokenList subst = {NULL, 0, 0};
  int status;

  status = collect_arguments(source, toks, count, name, lparen_index, &after,
                             &raw_args, &raw_arg_count);
  if (status != 0)
    return status;

  /* an empty argument list counts as zero arguments for a macro without
     parameters and as one empty argument otherwise (6.10.3p10) */
  if (raw_arg_count == 1 && macro->param_count == 0 && raw_args[0].count == 0)
    raw_arg_count = 0;

  {
    size_t named_count = macro->param_count;
    size_t param_slots = named_count + (macro->is_variadic ? 1 : 0);
    if (macro->is_variadic) {
      if (raw_arg_count < named_count) {
        status = pp_located_error(source, name, "missing macro argument");
        goto done;
      }
      PpTokenList *effective = calloc(param_slots, sizeof(PpTokenList));
      if (!effective) {
        status = -1;
        goto done;
      }
      for (size_t q = 0; q < named_count; ++q) {
        effective[q] = raw_args[q];
        raw_args[q].items = NULL;
        raw_args[q].count = raw_args[q].capacity = 0;
      }
      for (size_t q = named_count; q < raw_arg_count; ++q) {
        if (q > named_count) {
          Token *comma = token_create_pp(TOKEN_PP_PUNCTUATOR, ",", 1);
          if (!comma) {
            free(effective);
            status = -1;
            goto done;
          }
          comma->leading_space = true;
          comma->line = name->line;
          comma->column = name->column;
          comma->origin = name->origin;
          if (pp_token_list_push(&effective[named_count], comma) != 0) {
            token_destroy(comma);
            free(effective);
            status = -1;
            goto done;
          }
        }
        for (size_t j = 0; j < raw_args[q].count; ++j) {
          Token *copy = macro_token_clone(raw_args[q].items[j]);
          if (!copy || pp_token_list_push(&effective[named_count], copy) != 0) {
            if (copy)
              token_destroy(copy);
            free(effective);
            status = -1;
            goto done;
          }
        }
      }
      args_destroy(raw_args, raw_arg_count);
      raw_args = effective;
      raw_arg_count = param_slots;
    }
    if (raw_arg_count != param_slots) {
      status = pp_located_error(source, name,
                                raw_arg_count < param_slots
                                    ? "missing macro argument"
                                    : "surplus macro argument");
      goto done;
    }
    if (!macro->is_variadic && raw_arg_count == 1 && macro->param_count == 0 &&
        raw_args[0].count == 0)
      raw_arg_count = 0;
  }
  size_t param_slots = macro->param_count + (macro->is_variadic ? 1 : 0);

  /* prescan: expand every argument used outside # and ## */
  if (param_slots) {
    plain = calloc(param_slots, sizeof(bool));
    expanded = calloc(param_slots, sizeof(PpTokenList));
    if (!plain || !expanded) {
      status = -1;
      goto done;
    }
    for (size_t k = 0; k < macro->count; ++k) {
      size_t p;
      if (!macro_param_index(macro, macro->replacement[k], &p))
        continue;
      bool left_paste = k > 0 && pp_is_paste_token(macro->replacement[k - 1]);
      bool right_paste =
          k + 1 < macro->count && pp_is_paste_token(macro->replacement[k + 1]);
      bool left_hash = k > 0 && pp_is_hash_token(macro->replacement[k - 1]);
      if (!left_paste && !right_paste && !left_hash)
        plain[p] = true;
    }
    for (size_t p = 0; p < param_slots; ++p) {
      if (!plain[p])
        continue;
      size_t ignored = 0;
      /* argument tokens carry their own true source positions, so a
         predefined name inside an argument resolves there, not at the
         invocation site (6.10.3.1 prescan) */
      status = expand_range(lexer, raw_args[p].items, 0, raw_args[p].count, set,
                            &expanded[p], &ignored, depth + 1, NULL);
      if (status != 0)
        goto done;
    }
  }

  status = substitute_invocation(lexer, macro, raw_args, expanded, &subst,
                                 use ? use : name);
  if (status != 0)
    goto done;

  /* rescan the substituted list with the invoking name disabled
     (6.10.3.4), then report the produced tokens at the use site */
  {
    PpHideSet node = {macro->name, set};
    size_t first = out->count;
    size_t ignored = 0;
    status = expand_range(lexer, subst.items, 0, subst.count, &node, out,
                          &ignored, depth + 1, use ? use : name);
    if (status == 0) {
      rewrite_use_site(out->items, first, out->count, name);
      *next_index = after;
    }
  }

done:
  pp_token_list_destroy(&subst);
  if (expanded) {
    for (size_t p = 0; p < macro->param_count + (macro->is_variadic ? 1 : 0);
         ++p)
      pp_token_list_destroy(&expanded[p]);
    free(expanded);
  }
  free(plain);
  args_destroy(raw_args, raw_arg_count);
  return status;
}

/*
 * Paste the ## operators of an object-like replacement list (6.10.3.3):
 * the operands are plain replacement tokens, a chain pastes left to
 * right, and the result carries the left operand's site.  A ## at an
 * edge is diagnosed when the macro is defined.  Returns 0, a positive
 * status after a located diagnostic, or -1 when out of memory.
 */
static int paste_object_replacement(Lexer *lexer, const Macro *macro,
                                    PpTokenList *out, const Token *use) {
  Source *source = lexer->pp_source;
  for (size_t k = 0; k < macro->count; ++k) {
    const Token *t = macro->replacement[k];
    if (pp_is_paste_token(t) && out->count > 0 && k + 1 < macro->count) {
      const Token *right = macro->replacement[k + 1];
      Token *left = out->items[out->count - 1];
      size_t left_length = strlen(left->spelling);
      size_t right_length = strlen(right->spelling);
      char *combined = malloc(left_length + right_length + 1);
      if (!combined)
        return -1;
      memcpy(combined, left->spelling, left_length);
      memcpy(combined + left_length, right->spelling, right_length);
      combined[left_length + right_length] = '\0';
      int kind = TOKEN_PP_OTHER;
      if (!lexer_pp_single_token(combined, left_length + right_length, &kind)) {
        int status = pp_located_error(
            source, t, "macro paste does not form a valid preprocessing token");
        free(combined);
        return status;
      }
      Token *pasted =
          paste_token(left, combined, left_length + right_length, kind);
      free(combined);
      if (!pasted)
        return -1;
      token_destroy(left);
      out->items[out->count - 1] = pasted;
      ++k;
      continue;
    }
    if (push_primed_copy(out, t, use) != 0)
      return -1;
  }
  return 0;
}

int expand_range(Lexer *lexer, Token **toks, size_t begin, size_t end,
                 const PpHideSet *set, PpTokenList *out, size_t *next,
                 unsigned depth, const Token *use) {
  Source *source = lexer->pp_source;
  size_t i = begin;

  while (i < end) {
    const Token *tok = toks[i];

    /* the newline closes the logical line being expanded; it is kept so
       directive lines and text lines stay separated */
    if (tok->kind == TOKEN_PP_NEWLINE) {
      if (push_copy(out, tok) != 0)
        return -1;
      *next = i + 1;
      return 0;
    }

    const Macro *macro = NULL;
    if (tok->kind == TOKEN_PP_IDENTIFIER &&
        !pp_hide_set_contains(set, tok->spelling))
      macro = macro_table_find(lexer->pp_macros, tok->spelling);
    if (!macro) {
      /* predefined names expand only when the table missed and no hide
         set from a rescanned replacement shields them */
      if (tok->kind == TOKEN_PP_IDENTIFIER &&
          !pp_hide_set_contains(set, tok->spelling)) {
        size_t first = out->count;
        int dyn = predefined_push(lexer, out, tok, use);
        if (dyn < 0)
          return -1;
        if (dyn > 0) {
          rewrite_use_site(out->items, first, out->count, tok);
          ++i;
          continue;
        }
      }
      if (push_copy(out, tok) != 0)
        return -1;
      ++i;
      continue;
    }

    if (depth >= EXPANSION_DEPTH_MAX)
      return pp_located_error(source, tok, "macro expansion too deep");

    if (macro->kind == MACRO_OBJECT) {
      PpHideSet node = {macro->name, set};
      size_t first = out->count;
      size_t ignored = 0;
      /* an object-like replacement pastes its ## before the rescan
         (6.10.3.3); the operands are plain replacement tokens */
      bool pastes = false;
      for (size_t k = 0; k < macro->count; ++k)
        if (pp_is_paste_token(macro->replacement[k])) {
          pastes = true;
          break;
        }
      int sub;
      if (pastes) {
        PpTokenList joined = {NULL, 0, 0};
        sub = paste_object_replacement(lexer, macro, &joined, use ? use : tok);
        if (sub == 0)
          sub = expand_range(lexer, joined.items, 0, joined.count, &node, out,
                             &ignored, depth + 1, use ? use : tok);
        pp_token_list_destroy(&joined);
      } else {
        /* the rescan input must carry the use site so a nested
           invocation's arguments (and predefined names in them) resolve
           there, not at the definition (6.10.3.4) */
        PpTokenList primed = {NULL, 0, 0};
        for (size_t k = 0; k < macro->count; ++k) {
          if (push_primed_copy(&primed, macro->replacement[k],
                               use ? use : tok) != 0) {
            pp_token_list_destroy(&primed);
            return -1;
          }
        }
        sub = expand_range(lexer, primed.items, 0, primed.count, &node, out,
                           &ignored, depth + 1, use ? use : tok);
        pp_token_list_destroy(&primed);
      }
      if (sub != 0)
        return sub;
      rewrite_use_site(out->items, first, out->count, tok);
      ++i;
      continue;
    }

    /* function-like: the '(' may sit on a later logical line, and the
       identifier alone is left alone when there is none (6.10.3p10) */
    size_t j = i + 1;
    while (j < end && toks[j]->kind == TOKEN_PP_NEWLINE)
      ++j;
    if (j >= end || !pp_is_lparen_token(toks[j])) {
      if (push_copy(out, tok) != 0)
        return -1;
      ++i;
      continue;
    }

    int sub = expand_function_invocation(lexer, macro, tok, toks, end, j, set,
                                         depth, out, &i, use ? use : tok);
    if (sub != 0)
      return sub;
  }

  *next = end;
  return 0;
}
