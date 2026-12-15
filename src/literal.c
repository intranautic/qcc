/*
 * Literal conversion and concatenation (C99 5.1.1.2 phase 7): adjacent
 * string literals are joined into one token and unsupported literal forms
 * are diagnosed.  The pass is spelling-level work only -- no literal value
 * is folded -- and runs inside lexer_classify, after macro expansion, so
 * pieces produced by expansion join the same way.  The parser is unchanged:
 * it sees one TOKEN_PP_STRING where the scan produced several.
 */

#include <stdlib.h>
#include <string.h>

#include "qcc/lexer.h"
#include "qcc/preprocess.h"
#include "qcc/token.h"

static int literal_is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

static int literal_is_octal(char c) {
  return c >= '0' && c <= '7';
}

/*
 * Inspect one string or character literal spelling (C99 6.4.4.3-6.4.4.5).
 * Returns NULL when the literal is supported as scanned, or the diagnostic
 * its content deserves: a wide string (L"...") reports `unsupported wide
 * string literal`; every other unsupported form -- a wide character literal
 * (L'...'), a universal character name (\u, \U) or an escape the C99 grammar
 * does not define -- reports `unsupported literal form`.
 */
static const char* literal_problem(const Token* tok) {
  const char* s = tok->spelling;
  size_t n = s ? strlen(s) : 0;

  /* The scanner rejects unterminated literals, so quotes always pair up. */
  if (n < 2)
    return NULL;

  if (s[0] == 'L' && (s[1] == '"' || s[1] == '\''))
    return tok->kind == TOKEN_PP_STRING ? "unsupported wide string literal"
                                        : "unsupported literal form";

  /* The interior is s[1..n-2), one past the closing quote. */
  size_t i = 1;
  while (i < n - 1) {
    if (s[i] != '\\') {
      ++i;
      continue;
    }
    size_t j = i + 1;
    if (j >= n - 1)
      return "unsupported literal form"; /* backslash runs into the quote */
    if (s[j] == 'u' || s[j] == 'U')
      return "unsupported literal form"; /* universal character name */
    if (s[j] == 'x') {
      /* A hexadecimal escape needs at least one hex digit. */
      if (j + 1 >= n - 1 || !literal_is_hex(s[j + 1]))
        return "unsupported literal form";
      i = j + 1;
      while (i < n - 1 && literal_is_hex(s[i]))
        ++i;
      continue;
    }
    if (literal_is_octal(s[j])) {
      /* An octal escape counts at most three octal digits. */
      i = j;
      for (int digits = 0; digits < 3 && i < n - 1 && literal_is_octal(s[i]);
           ++digits)
        ++i;
      continue;
    }
    switch (s[j]) {
      case '\'': case '"': case '?': case '\\':
      case 'a': case 'b': case 'f': case 'n': case 'r': case 't': case 'v':
        i = j + 1;
        continue;
      default:
        return "unsupported literal form";
    }
  }
  return NULL;
}

/*
 * Append the contents of `member` (everything between its quotes) to the
 * first literal's spelling, keeping one closing quote.  Consumes nothing;
 * the caller destroys the member.  Returns 0, or -1 when out of memory.
 */
static int literal_append(Token* first, const Token* member) {
  size_t keep = strlen(first->spelling) - 1; /* without the closing quote */
  size_t add = strlen(member->spelling) - 2; /* without either quote */
  char* grown = realloc(first->spelling, keep + add + 2);
  if (!grown)
    return -1;
  memcpy(grown + keep, member->spelling + 1, add);
  grown[keep + add] = '"';
  grown[keep + add + 1] = '\0';
  first->spelling = grown;
  first->length = (int)(keep + add + 2);
  /* A member of another origin (an include splice) keeps the first end. */
  if (member->origin == first->origin) {
    first->phys_end = member->phys_end;
    first->end_line = member->end_line;
    first->end_column = member->end_column;
  }
  return 0;
}

/*
 * Concatenate the run of TOKEN_PP_STRING tokens starting at toks[*i]:
 * every further string literal, skipping the newlines in the gap, is
 * appended to `first` and destroyed together with those newlines; *i is
 * left at the last absorbed member so the caller resumes after the run.
 * Diagnoses an unsupported member through `source`.  Returns 0, a
 * positive diagnostic status, or -1.
 */
static int literal_run(Token* first, Token** toks, size_t count, size_t* i,
                       Source* source) {
  const char* problem = literal_problem(first);
  if (problem)
    return pp_located_error(source, first, problem);

  for (;;) {
    size_t j = *i + 1;
    while (j < count && toks[j] && toks[j]->kind == TOKEN_PP_NEWLINE)
      ++j;
    if (j >= count || !toks[j] || toks[j]->kind != TOKEN_PP_STRING)
      break;
    problem = literal_problem(toks[j]);
    if (problem)
      return pp_located_error(source, toks[j], problem);
    if (literal_append(first, toks[j]) != 0)
      return -1;
    /* The gap newlines and the absorbed member all disappear. */
    for (size_t k = *i + 1; k <= j; ++k)
      token_destroy(toks[k]);
    *i = j;
  }
  return 0;
}

int literal_convert(Token** toks, size_t count, Source* source) {
  if (!toks)
    return -1;

  size_t w = 0;
  size_t i = 0;
  while (i < count) {
    Token* tok = toks[i];
    if (!tok)
      return -1;

    if (tok->kind == TOKEN_PP_STRING) {
      int status = literal_run(tok, toks, count, &i, source);
      if (status != 0)
        return status;
    } else if (tok->kind == TOKEN_PP_CHARACTER) {
      const char* problem = literal_problem(tok);
      if (problem)
        return pp_located_error(source, tok, problem);
    }

    toks[w++] = tok;
    ++i;
  }

  /*
   * Compaction shifted every survivor left, so the vacated slots are
   * exactly the tail; NULLing them lets the caller trim its count.
   */
  for (size_t k = w; k < count; ++k)
    toks[k] = NULL;
  return 0;
}
