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

  if (s[0] == 'L' && s[1] == '\'')
    return "unsupported literal form";

  /* The interior is s[1..n-2), or s[2..n-2) for a wide string. */
  size_t i = (s[0] == 'L' && s[1] == '"') ? 2 : 1;
  while (i < n - 1) {
    if (s[i] != '\\') {
      ++i;
      continue;
    }
    size_t j = i + 1;
    if (j >= n - 1)
      return "unsupported literal form"; /* backslash runs into the quote */
    if (s[j] == 'u' || s[j] == 'U') {
      size_t width = s[j] == 'u' ? 4 : 8;
      if (s[0] != 'L' || j + width >= n - 1)
        return "unsupported literal form";
      for (size_t k = 1; k <= width; ++k)
        if (!literal_is_hex(s[j + k]))
          return "unsupported literal form";
      i = j + width + 1;
      continue;
    }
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
      case 'a': case 'b': case 'e': case 'f': case 'n': case 'r': case 't': case 'v':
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
  size_t fpref = (first->spelling[0] == 'L') ? 1 : 0;
  size_t mpref = (member->spelling[0] == 'L') ? 1 : 0;
  size_t fstart = fpref + 1;
  size_t mstart = mpref + 1;
  size_t flen = strlen(first->spelling);
  size_t mlen = strlen(member->spelling);
  size_t fcontent = flen > fstart + 1 ? flen - fstart - 1 : 0;
  size_t mcontent = mlen > mstart + 1 ? mlen - mstart - 1 : 0;
  int wide = fpref || mpref;
  size_t total = (wide ? 1 : 0) + 2 + fcontent + mcontent + 1;
  char* grown = malloc(total);
  size_t w = 0;
  if (!grown)
    return -1;
  if (wide)
    grown[w++] = 'L';
  grown[w++] = '"';
  if (fcontent) {
    memcpy(grown + w, first->spelling + fstart, fcontent);
    w += fcontent;
  }
  if (mcontent) {
    memcpy(grown + w, member->spelling + mstart, mcontent);
    w += mcontent;
  }
  grown[w++] = '"';
  grown[w] = '\0';
  free(first->spelling);
  first->spelling = grown;
  first->length = (int)w;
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
    /* The gap newlines and the absorbed member all disappear; clearing
       each slot keeps the array free of dangling pointers even when a
       later member turns out unsupported and conversion stops early. */
    for (size_t k = *i + 1; k <= j; ++k) {
      token_destroy(toks[k]);
      toks[k] = NULL;
    }
    *i = j;
  }
  return 0;
}

int literal_convert(Token** toks, size_t count, Source* source) {
  if (!toks)
    return -1;

  size_t w = 0;
  size_t i = 0;
  int status = 0;
  while (i < count) {
    Token* tok = toks[i];
    if (!tok) {
      /* an absorbed member leaves a hole; it is skipped, not copied */
      ++i;
      continue;
    }

    if (tok->kind == TOKEN_PP_STRING) {
      status = literal_run(tok, toks, count, &i, source);
      if (status != 0)
        break;
    } else if (tok->kind == TOKEN_PP_CHARACTER) {
      const char* problem = literal_problem(tok);
      if (problem) {
        status = pp_located_error(source, tok, problem);
        break;
      }
    }

    /* vacate the old slot so a shifted survivor never appears twice */
    toks[i] = NULL;
    toks[w++] = tok;
    ++i;
  }

  /*
   * Fail-safe compaction before ANY exit (error or success): every
   * surviving token sits exactly once at the front and the rest of the
   * array is NULL, so the caller may safely walk it with an untrimmed
   * count and the remaining tokens are each destroyed once.
   */
  {
    size_t out = 0;
    for (size_t k = 0; k < count; ++k) {
      Token* tok = toks[k];
      if (!tok)
        continue;
      toks[k] = NULL;
      toks[out++] = tok;
    }
  }
  return status;
}
