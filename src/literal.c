/*
 * Literal conversion and concatenation (C99 5.1.1.2 phase 6): adjacent
 * string literals are joined into one token and unsupported literal forms
 * are diagnosed.  The pass is spelling-level work only -- no literal value
 * is folded -- and runs inside lexer_classify, after macro expansion, so
 * pieces produced by expansion join the same way.  The parser is unchanged:
 * it sees one TOKEN_PP_STRING where the scan produced several.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/lexer.h"
#include "qcc/literal.h"
#include "qcc/preprocess.h"
#include "qcc/token.h"

static int literal_is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

static int literal_is_octal(char c) { return c >= '0' && c <= '7'; }

/*
 * Inspect one string or character literal spelling (C99 6.4.4.3-6.4.4.5).
 * Returns NULL when the literal is supported as scanned, or the diagnostic
 * its content deserves: a wide string (L"...") reports `unsupported wide
 * string literal`; every other unsupported form -- a wide character literal
 * (L'...'), a universal character name (\u, \U) or an escape the C99 grammar
 * does not define -- reports `unsupported literal form`.
 */
static const char *literal_problem(const Token *tok) {
  const char *s = tok->spelling;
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
    case '\'':
    case '"':
    case '?':
    case '\\':
    case 'a':
    case 'b':
    case 'e':
    case 'f':
    case 'n':
    case 'r':
    case 't':
    case 'v':
      i = j + 1;
      continue;
    default:
      return "unsupported literal form";
    }
  }
  return NULL;
}

/*
 * Consumption state of the first literal's interior, mirroring how
 * literal_decode_string folds escapes: a hexadecimal escape leaves an open
 * digit run when its digits reach the interior end, and an octal escape
 * leaves an open run when fewer than three octal digits reach the end.
 * An open run would continue into an appended member's leading hex digits,
 * folding bytes across the literal boundary.
 */
static void literal_interior_run_open(const char *s, size_t n, int *hex_open,
                                      int *oct_open) {
  size_t i = 0;
  *hex_open = 0;
  *oct_open = 0;
  while (i < n) {
    char e;
    *hex_open = 0;
    *oct_open = 0;
    if (s[i] != '\\') {
      ++i;
      continue;
    }
    if (i + 1 >= n)
      break; /* malformed interior; the validator rejects it earlier */
    e = s[i + 1];
    if (e == 'x') {
      i += 2;
      while (i < n && literal_is_hex(s[i]))
        ++i;
      if (i == n)
        *hex_open = 1;
      continue;
    }
    if (literal_is_octal(e)) {
      int digits = 1;
      i += 2;
      while (digits < 3 && i < n && literal_is_octal(s[i])) {
        ++i;
        ++digits;
      }
      if (i == n && digits < 3)
        *oct_open = 1;
      continue;
    }
    if (e == 'u' || e == 'U') {
      size_t width = e == 'u' ? 4 : 8;
      if (i + 2 + width > n)
        break;
      i += 2 + width;
      continue;
    }
    i += 2;
  }
}

/*
 * Append the contents of `member` (everything between its quotes) to the
 * first literal's spelling, keeping one closing quote.  Consumes nothing;
 * the caller destroys the member.  Returns 0, or -1 when out of memory.
 */
static int literal_append(Token *first, const Token *member) {
  size_t fpref = (first->spelling[0] == 'L') ? 1 : 0;
  size_t mpref = (member->spelling[0] == 'L') ? 1 : 0;
  size_t fstart = fpref + 1;
  size_t mstart = mpref + 1;
  size_t flen = strlen(first->spelling);
  size_t mlen = strlen(member->spelling);
  size_t fcontent = flen > fstart + 1 ? flen - fstart - 1 : 0;
  size_t mcontent = mlen > mstart + 1 ? mlen - mstart - 1 : 0;
  int wide = fpref || mpref;
  int hex_open = 0, oct_open = 0;
  const char *mint = member->spelling + mstart;
  size_t guarded = 0;
  size_t total;
  char *grown;
  size_t w = 0;

  /*
   * Escapes fold per literal (C99 5.1.1.2 phase 5), but the join is
   * spelling-level, so an open digit run at the first interior's end would
   * swallow the member's leading hex digits at decode time.  Re-escape
   * that leading run as \xNN so the run terminates at the boundary.
   */
  literal_interior_run_open(first->spelling + fstart, fcontent, &hex_open,
                            &oct_open);
  /* An open octal run guards with hex digits too: octal digits are a
   * subset of hex, so re-escaping the leading run as \xNN over-covers
   * and decodes to the identical characters. */
  if (mcontent > 0 && ((hex_open && literal_is_hex(mint[0])) ||
                       (oct_open && literal_is_octal(mint[0])))) {
    while (guarded < mcontent && literal_is_hex(mint[guarded]))
      ++guarded;
  }
  total = (wide ? 1 : 0) + 2 + fcontent + mcontent + 3 * guarded + 1;
  grown = malloc(total);
  if (!grown)
    return -1;
  if (wide)
    grown[w++] = 'L';
  grown[w++] = '"';
  if (fcontent) {
    memcpy(grown + w, first->spelling + fstart, fcontent);
    w += fcontent;
  }
  for (size_t k = 0; k < guarded; ++k) {
    static const char digits[] = "0123456789abcdef";
    grown[w++] = '\\';
    grown[w++] = 'x';
    grown[w++] = digits[(mint[k] >> 4) & 0xf];
    grown[w++] = digits[mint[k] & 0xf];
  }
  if (mcontent > guarded) {
    memcpy(grown + w, mint + guarded, mcontent - guarded);
    w += mcontent - guarded;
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
static int literal_run(Token *first, Token **toks, size_t count, size_t *i,
                       Source *source) {
  const char *problem = literal_problem(first);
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

int literal_convert(Token **toks, size_t count, Source *source) {
  if (!toks)
    return -1;

  size_t w = 0;
  size_t i = 0;
  int status = 0;
  while (i < count) {
    Token *tok = toks[i];
    if (!tok) {
      /* an absorbed member leaves a hole; it is skipped, not copied */
      ++i;
      continue;
    }

    size_t start = i;
    if (tok->kind == TOKEN_PP_STRING) {
      status = literal_run(tok, toks, count, &i, source);
      if (status != 0)
        break;
    } else if (tok->kind == TOKEN_PP_CHARACTER) {
      const char *problem = literal_problem(tok);
      if (problem) {
        status = pp_located_error(source, tok, problem);
        break;
      }
    }

    /* vacate both the original slot and the last absorbed slot so a
       shifted survivor never appears twice */
    toks[start] = NULL;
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
      Token *tok = toks[k];
      if (!tok)
        continue;
      toks[k] = NULL;
      toks[out++] = tok;
    }
  }
  return status;
}

/* --- literal decoding and constant evaluation ------------------------- */

static int literal_hex_value(unsigned char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

int literal_decode_char(const char *spelling, int64_t *out) {
  const char *s = spelling;
  int wide = 0;
  uint64_t value = 0;
  size_t count = 0;

  if (!s || !out)
    return LITERAL_ERR_INVALID;
  if (*s == 'L') {
    wide = 1;
    s++;
  }
  if (*s != '\'')
    return LITERAL_ERR_INVALID;
  s++;
  if (*s == '\0' || *s == '\'')
    return LITERAL_ERR_EMPTY;
  while (*s && *s != '\'') {
    unsigned long ch;
    if (*s == '\\') {
      char e;
      s++;
      if (!*s)
        return LITERAL_ERR_ESCAPE;
      e = *s++;
      switch (e) {
      case 'n':
        ch = '\n';
        break;
      case 't':
        ch = '\t';
        break;
      case 'r':
        ch = '\r';
        break;
      case 'v':
        ch = '\v';
        break;
      case 'f':
        ch = '\f';
        break;
      case 'a':
        ch = '\a';
        break;
      case 'b':
        ch = '\b';
        break;
      case '\\':
        ch = '\\';
        break;
      case '\'':
        ch = '\'';
        break;
      case '"':
        ch = '"';
        break;
      case '?':
        ch = '?';
        break;
      case 'x': {
        int digit;
        int any = 0;
        ch = 0;
        while ((digit = literal_hex_value((unsigned char)*s)) >= 0) {
          ch = (ch << 4) | (unsigned long)digit;
          any = 1;
          s++;
        }
        if (!any)
          return LITERAL_ERR_ESCAPE;
        break;
      }
      default:
        if (e >= '0' && e <= '7') {
          int digits = 1;
          ch = (unsigned long)(e - '0');
          while (digits < 3 && *s >= '0' && *s <= '7') {
            ch = (ch << 3) | (unsigned long)(*s - '0');
            s++;
            digits++;
          }
        } else {
          return LITERAL_ERR_ESCAPE;
        }
        break;
      }
    } else {
      ch = (unsigned char)*s;
      s++;
    }
    if (!wide && count == 0 && ch > 127)
      ch = (unsigned long)(long)(signed char)(unsigned char)ch;
    value = (value << 8) | (ch & 0xffu);
    count++;
  }
  if (*s != '\'')
    return LITERAL_ERR_UNTERMINATED;
  s++;
  if (*s != '\0')
    return LITERAL_ERR_INVALID;
  if (count == 0)
    return LITERAL_ERR_EMPTY;
  *out = (int64_t)value;
  return LITERAL_OK;
}

int literal_decode_string(const char *spelling, DecodedString *out) {
  const char *s = spelling;
  int wide = 0;
  int closed = 0;
  unsigned char *data;
  size_t units = 0;

  if (!spelling || !out)
    return LITERAL_ERR_INVALID;
  memset(out, 0, sizeof *out);
  if (s[0] == 'L') {
    wide = 1;
    s++;
  }
  if (s[0] != '"')
    return LITERAL_ERR_INVALID;
  s++;
  data = (unsigned char *)calloc(strlen(s) * 4 + 4, 1);
  if (!data)
    return LITERAL_ERR_INVALID;
  while (*s) {
    unsigned long cp;
    if (*s == '"') {
      s++;
      closed = 1;
      break;
    }
    if (*s == '\\') {
      char e;
      s++;
      if (!*s) {
        free(data);
        return LITERAL_ERR_UNTERMINATED;
      }
      e = *s++;
      switch (e) {
      case 'n':
        cp = '\n';
        break;
      case 't':
        cp = '\t';
        break;
      case 'r':
        cp = '\r';
        break;
      case 'v':
        cp = '\v';
        break;
      case 'f':
        cp = '\f';
        break;
      case 'a':
        cp = '\a';
        break;
      case 'b':
        cp = '\b';
        break;
      case 'e':
        cp = 27;
        break;
      case '\\':
        cp = '\\';
        break;
      case '\'':
        cp = '\'';
        break;
      case '"':
        cp = '"';
        break;
      case '?':
        cp = '?';
        break;
      case 'x': {
        int digit;
        int any = 0;
        cp = 0;
        while ((digit = literal_hex_value((unsigned char)*s)) >= 0) {
          cp = (cp << 4) | (unsigned long)digit;
          any = 1;
          s++;
        }
        if (!any) {
          free(data);
          return LITERAL_ERR_ESCAPE;
        }
        break;
      }
      case 'u':
      case 'U': {
        int width = e == 'u' ? 4 : 8;
        if (!wide) {
          free(data);
          return LITERAL_ERR_INVALID;
        }
        cp = 0;
        for (int k = 0; k < width; ++k) {
          int digit = literal_hex_value((unsigned char)s[k]);
          if (digit < 0) {
            free(data);
            return LITERAL_ERR_ESCAPE;
          }
          cp = (cp << 4) | (unsigned long)digit;
        }
        s += width;
        break;
      }
      default:
        if (e >= '0' && e <= '7') {
          int digits = 1;
          cp = (unsigned long)(e - '0');
          while (digits < 3 && *s >= '0' && *s <= '7') {
            cp = (cp << 3) | (unsigned long)(*s - '0');
            s++;
            digits++;
          }
        } else {
          free(data);
          return LITERAL_ERR_ESCAPE;
        }
        break;
      }
    } else if (wide) {
      cp = (unsigned char)*s;
      s++;
    } else {
      data[units++] = (unsigned char)*s;
      s++;
      continue;
    }
    if (wide) {
      data[units * 4] = (unsigned char)(cp & 0xffu);
      data[units * 4 + 1] = (unsigned char)((cp >> 8) & 0xffu);
      data[units * 4 + 2] = (unsigned char)((cp >> 16) & 0xffu);
      data[units * 4 + 3] = (unsigned char)((cp >> 24) & 0xffu);
    } else {
      data[units] = (unsigned char)(cp & 0xffu);
    }
    units++;
  }
  if (!closed) {
    free(data);
    return LITERAL_ERR_UNTERMINATED;
  }
  if (*s != '\0') {
    free(data);
    return LITERAL_ERR_INVALID;
  }
  out->data = data;
  out->wide = wide;
  out->units = units;
  out->bytes = units * (wide ? 4u : 1u);
  return LITERAL_OK;
}

void literal_decoded_string_free(DecodedString *value) {
  if (!value)
    return;
  free(value->data);
  memset(value, 0, sizeof *value);
}

static int literal_has_float_shape(const char *s) {
  for (const char *p = s; p && *p; ++p)
    if (*p == '.' || *p == 'e' || *p == 'E' || *p == 'p' || *p == 'P' ||
        *p == 'f' || *p == 'F')
      return 1;
  return 0;
}

static int literal_int_invalid(const char *s) {
  return literal_has_float_shape(s) ? LITERAL_INT_FLOAT : LITERAL_INT_INVALID;
}

int literal_parse_int(const char *s, LiteralIntInfo *out) {
  const char *p;
  unsigned long long value = 0;
  size_t seen = 0;
  int base = 10;
  int ucount = 0;
  int lcount = 0;
  char lcase = 0;

  if (!s || !*s || !out)
    return LITERAL_INT_INVALID;
  p = s;
  if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
    base = 16;
    p += 2;
    if (*p == '\0' || !literal_is_hex(*p))
      return literal_int_invalid(s);
  } else if (p[0] == '0') {
    base = 8;
    value = 0;
    seen = 1;
    p++;
  }
  for (; *p; ++p) {
    int d = -1;
    char c = *p;
    if (c >= '0' && c <= '9')
      d = c - '0';
    else if (base == 16 && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
      d = (c | 32) - 'a' + 10;
    else
      break;
    if (d < 0 || d >= base)
      break;
    if (value > (ULLONG_MAX - (unsigned long long)d) / (unsigned)base)
      return LITERAL_INT_TOO_LARGE;
    value = value * (unsigned)base + (unsigned long long)d;
    seen++;
  }
  if (!seen)
    return literal_int_invalid(s);
  if (*p == 'u' || *p == 'U') {
    ucount = 1;
    p++;
  }
  if (*p == 'i' || *p == 'I') {
    int bits = 0;
    char c1 = p[1], c2 = p[2];
    if (c1 == '8') {
      bits = 8;
      p += 2;
    } else if (c1 == '1' && c2 == '6') {
      bits = 16;
      p += 3;
    } else if (c1 == '3' && c2 == '2') {
      bits = 32;
      p += 3;
    } else if (c1 == '6' && c2 == '4') {
      bits = 64;
      p += 3;
    } else {
      return literal_int_invalid(s);
    }
    if (bits == 64)
      lcount = 2;
    if (*p == 'u' || *p == 'U')
      return literal_int_invalid(s);
  } else {
    while (*p == 'l' || *p == 'L') {
      if (lcase == 0)
        lcase = *p;
      else if (*p != lcase)
        return literal_int_invalid(s);
      lcount++;
      if (lcount > 2)
        return literal_int_invalid(s);
      p++;
    }
    if (ucount == 0 && (*p == 'u' || *p == 'U')) {
      ucount = 1;
      p++;
    }
  }
  if (*p)
    return literal_int_invalid(s);
  out->value = value;
  out->decimal = !(s[0] == '0' && s[1] != '\0');
  out->longs = lcount;
  out->unsigned_suffix = ucount;
  return LITERAL_INT_OK;
}

int literal_classify_float_spelling(const char *s, int *is_float,
                                    int *is_long) {
  size_t i = 0;
  int is_hex;
  int dot = 0, exp = 0;
  if (!s || !*s)
    return -1;
  is_hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
  if (is_hex) {
    i = 2;
    while (literal_is_hex(s[i]))
      i++;
    if (s[i] == '.') {
      dot = 1;
      i++;
      while (literal_is_hex(s[i]))
        i++;
    }
    if (s[i] == 'p' || s[i] == 'P') {
      exp = 1;
      i++;
      if (s[i] == '+' || s[i] == '-')
        i++;
      while (s[i] >= '0' && s[i] <= '9')
        i++;
    }
  } else {
    while (s[i] >= '0' && s[i] <= '9')
      i++;
    if (s[i] == '.') {
      dot = 1;
      i++;
      while (s[i] >= '0' && s[i] <= '9')
        i++;
    }
    if (s[i] == 'e' || s[i] == 'E') {
      exp = 1;
      i++;
      if (s[i] == '+' || s[i] == '-')
        i++;
      while (s[i] >= '0' && s[i] <= '9')
        i++;
    }
  }
  if (!dot && !exp)
    return 0;
  if (is_float)
    *is_float = 0;
  if (is_long)
    *is_long = 0;
  if (s[i] == 'f' || s[i] == 'F') {
    if (is_float)
      *is_float = 1;
    i++;
  } else if (s[i] == 'l' || s[i] == 'L') {
    if (is_long)
      *is_long = 1;
    i++;
  }
  return s[i] == '\0' ? 1 : -1;
}

int literal_parse_float(const char *s, double *out) {
  char *end = NULL;
  double d;
  if (!s || !*s || !out)
    return -1;
  d = strtod(s, &end);
  if (end == s)
    return -1;
  while (*end == 'f' || *end == 'F' || *end == 'l' || *end == 'L')
    end++;
  if (*end)
    return -1;
  *out = d;
  return 0;
}

int literal_parse_int_value(const char *s, int64_t *out) {
  LiteralIntInfo info;
  if (!s || !*s || !out)
    return -1;
  if (s[0] == '\'' || (s[0] == 'L' && s[1] == '\''))
    return literal_decode_char(s, out) == LITERAL_OK ? 0 : -1;
  if (s[0] == 'L')
    return -1;
  if (literal_parse_int(s, &info) != LITERAL_INT_OK)
    return -1;
  *out = (int64_t)info.value;
  return 0;
}

static int const_type_unsigned(const Type *type) {
  if (!type)
    return 0;
  if (type->kind & (TYPE_POINTER | TYPE_ARRAY | TYPE_FUNCTION | TYPE_BOOL))
    return 1;
  return type_isunsign(type) ? 1 : 0;
}

static int const_type_bits(const Type *type) {
  if (!type)
    return 64;
  if (type->size <= 0)
    return 64;
  if (type->size >= 8)
    return 64;
  return (int)type->size * 8;
}

static int64_t const_normalize_int(const Type *type, uint64_t u) {
  int bits;
  if (!type)
    return (int64_t)u;
  if (type->kind & TYPE_BOOL)
    return u ? 1 : 0;
  bits = const_type_bits(type);
  if (bits < 64) {
    uint64_t mask = (1ULL << bits) - 1;
    u &= mask;
    if (!const_type_unsigned(type) && (u & (1ULL << (bits - 1))))
      u |= ~mask;
  }
  return (int64_t)u;
}

static int const_is_zero(const ConstValue *v) {
  return v->is_float ? v->d == 0.0 : v->i == 0;
}

static double const_round_float(const Type *type, double d) {
  if (type && TYPE_IS_FLOATING(type) && type->size == 4)
    return (double)(float)d;
  return d;
}

static int const_fail(const Node **bad, const Node *node) {
  if (bad)
    *bad = node;
  return 0;
}

static int const_convert(ConstValue *v, const Type *src, const Type *dst,
                         unsigned flags, const Node **bad, const Node *at) {
  if (!dst || (dst->kind & TYPE_VOID))
    return const_fail(bad, at);
  if (!src)
    src = v->type;
  if (v->is_float) {
    if (TYPE_IS_FLOATING(dst)) {
      double d = v->d;
      if (!(flags & CONST_ALLOW_FLOAT))
        return const_fail(bad, at);
      if (dst->size > 0 && dst->size != 4 && dst->size != 8)
        return const_fail(bad, at);
      v->d = const_round_float(dst, d);
      v->is_float = 1;
      v->type = dst;
      return 1;
    }
    if (!(flags & CONST_ALLOW_FLOAT))
      return const_fail(bad, at);
    if (dst->kind & TYPE_BOOL) {
      v->i = v->d != 0.0;
      v->is_float = 0;
      v->type = dst;
      return 1;
    }
    if (!(v->d >= -9223372036854775808.0 && v->d < 9223372036854775808.0))
      return const_fail(bad, at);
    v->i = const_normalize_int(dst, (uint64_t)(int64_t)v->d);
    v->is_float = 0;
    v->type = dst;
    return 1;
  }
  if (TYPE_IS_FLOATING(dst)) {
    double d;
    if (!(flags & CONST_ALLOW_FLOAT))
      return const_fail(bad, at);
    if (dst->size > 0 && dst->size != 4 && dst->size != 8)
      return const_fail(bad, at);
    if (const_type_unsigned(src))
      d = (double)(uint64_t)v->i;
    else
      d = (double)v->i;
    v->is_float = 1;
    v->d = const_round_float(dst, d);
    v->type = dst;
    return 1;
  }
  v->is_float = 0;
  v->i = const_normalize_int(dst, (uint64_t)v->i);
  v->type = dst;
  return 1;
}

static int const_eval_node(const Node *node, const ConstResolver *resolver,
                           unsigned flags, ConstValue *out, const Node **bad);

static const char *const_node_op(const Node *node) {
  if (node->sem_op)
    return node->sem_op;
  return (node->e.op && node->e.op->spelling) ? node->e.op->spelling : NULL;
}

static int const_op_is(const char *op, const char *name, const char *symbol) {
  return op && (!strcmp(op, name) || (symbol && !strcmp(op, symbol)));
}

static int const_shift_fits(const Node *node, const Type *type, int64_t lhs,
                            int64_t rhs, int left, int64_t *out,
                            const Node **bad) {
  int width = type && type->size > 0 ? (int)type->size * 8
                                     : (node->type && node->type->size > 0
                                            ? (int)node->type->size * 8
                                            : 64);
  int lunsigned = type ? const_type_unsigned(type)
                       : (node->type ? const_type_unsigned(node->type) : 0);
  const Type *result_type = node->type ? node->type : type;
  if (rhs < 0 || rhs >= width)
    return const_fail(bad, node);
  if (left) {
    int64_t maxval =
        width >= 64 ? 0x7fffffffffffffffLL : ((1LL << (width - 1)) - 1);
    if (!lunsigned && (lhs < 0 || lhs > (maxval >> rhs)))
      return const_fail(bad, node);
    *out = const_normalize_int(result_type, (uint64_t)lhs << rhs);
    return 1;
  }
  if (lunsigned)
    *out = const_normalize_int(result_type, (uint64_t)lhs >> rhs);
  else
    *out = const_normalize_int(result_type, (uint64_t)(lhs >> rhs));
  return 1;
}

static int const_eval_raw(const Node *node, const ConstResolver *resolver,
                          unsigned flags, ConstValue *out, const Node **bad) {
  const char *op;
  memset(out, 0, sizeof *out);
  if (!node)
    return const_fail(bad, node);
  switch (node->kind) {
  case NODE_CONST: {
    const Token *token = node->v.value;
    const char *spelling;
    if (!token || !token->spelling)
      return const_fail(bad, node);
    spelling = token->spelling;
    if (token->cclass == TOKEN_CLASS_CHAR || spelling[0] == '\'' ||
        (spelling[0] == 'L' && spelling[1] == '\'')) {
      int64_t cv;
      if (literal_decode_char(spelling, &cv) != LITERAL_OK)
        return const_fail(bad, node);
      out->i = cv;
      out->type = node->type ? node->type : pred_int;
      return 1;
    }
    {
      int isf = 0, islong = 0;
      int kind = literal_classify_float_spelling(spelling, &isf, &islong);
      if (kind < 0)
        return const_fail(bad, node);
      if (kind > 0) {
        double d;
        if (!(flags & CONST_ALLOW_FLOAT))
          return const_fail(bad, node);
        if (literal_parse_float(spelling, &d) != 0)
          return const_fail(bad, node);
        out->is_float = 1;
        out->type = node->type ? node->type : (isf ? pred_float : pred_double);
        if (islong && !node->type)
          return const_fail(bad, node);
        out->d = const_round_float(out->type, d);
        return 1;
      }
      {
        LiteralIntInfo info;
        if (literal_parse_int(spelling, &info) != LITERAL_INT_OK)
          return const_fail(bad, node);
        out->is_float = 0;
        out->i = (int64_t)info.value;
        out->type = node->type ? node->type : NULL;
        return 1;
      }
    }
  }
  case NODE_IDENT:
    if (node->symbol && node->symbol->is_enum_const) {
      out->i = (int64_t)node->symbol->enum_value;
      out->type = node->type;
      return 1;
    }
    if (resolver && resolver->ident) {
      int64_t value;
      if (resolver->ident(resolver->ctx, node, &value) == 0) {
        out->i = value;
        out->type = node->type;
        return 1;
      }
    }
    return const_fail(bad, node);
  case NODE_SIZEOF: {
    const Type *type = node->operand_type;
    if (!type && node->e.lhs)
      type = node->e.lhs->type;
    if (!type && resolver && resolver->sizeof_type)
      type = resolver->sizeof_type(resolver->ctx, node);
    if (!type || type->size <= 0)
      return const_fail(bad, node);
    out->i = type->size;
    out->type = node->type;
    return 1;
  }
  case NODE_TYPECAST: {
    ConstValue value;
    if (!(flags & CONST_ALLOW_CASTS) || !node->e.lhs)
      return const_fail(bad, node);
    if (!const_eval_node(node->e.lhs, resolver, flags, &value, bad))
      return 0;
    if (node->type) {
      if (!const_convert(&value, node->e.lhs->type, node->type, flags, bad,
                         node))
        return 0;
    }
    *out = value;
    return 1;
  }
  case NODE_UNARY: {
    ConstValue value;
    const char *unop = const_node_op(node);
    if (!node->e.lhs || !unop)
      return const_fail(bad, node);
    if (!const_eval_node(node->e.lhs, resolver, flags, &value, bad))
      return 0;
    if (const_op_is(unop, "pos", "+")) {
      *out = value;
      return 1;
    }
    if (const_op_is(unop, "lognot", "!")) {
      out->i = const_is_zero(&value) ? 1 : 0;
      out->type = node->type;
      return 1;
    }
    if (const_op_is(unop, "neg", "-")) {
      if (value.is_float) {
        value.d = -value.d;
        value.d = const_round_float(node->type, value.d);
      } else {
        value.i =
            const_normalize_int(node->type, (uint64_t)0 - (uint64_t)value.i);
      }
      if (node->type)
        value.type = node->type;
      *out = value;
      return 1;
    }
    if (const_op_is(unop, "bitnot", "~")) {
      if (value.is_float)
        return const_fail(bad, node);
      value.i = const_normalize_int(node->type, ~(uint64_t)value.i);
      if (node->type)
        value.type = node->type;
      *out = value;
      return 1;
    }
    return const_fail(bad, node);
  }
  case NODE_BINARY: {
    ConstValue a, b;
    const char *bop = const_node_op(node);
    int logical = 0;
    if (!node->e.lhs || !node->e.rhs || !bop)
      return const_fail(bad, node);
    if (const_op_is(bop, "comma", ",")) {
      if (!(flags & CONST_ALLOW_COMMA))
        return const_fail(bad, node);
      if (!const_eval_node(node->e.lhs, resolver, flags, &a, bad))
        return 0;
      if (!const_eval_node(node->e.rhs, resolver, flags, &b, bad))
        return 0;
      *out = b;
      return 1;
    }
    if (const_op_is(bop, "logand", "&&") || const_op_is(bop, "logor", "||")) {
      int is_and = const_op_is(bop, "logand", "&&");
      logical = 1;
      (void)logical;
      if (!const_eval_node(node->e.lhs, resolver, flags, &a, bad))
        return 0;
      if (flags & CONST_LC_SHORT) {
        int taken = is_and ? !const_is_zero(&a) : const_is_zero(&a);
        if (!taken) {
          out->i = is_and ? 0 : 1;
          out->type = node->type;
          return 1;
        }
      }
      if (!const_eval_node(node->e.rhs, resolver, flags, &b, bad))
        return 0;
      out->i = is_and ? (!const_is_zero(&a) && !const_is_zero(&b))
                      : (!const_is_zero(&a) || !const_is_zero(&b));
      out->type = node->type;
      return 1;
    }
    if (!const_eval_node(node->e.lhs, resolver, flags, &a, bad))
      return 0;
    if (!const_eval_node(node->e.rhs, resolver, flags, &b, bad))
      return 0;
    if (a.is_float || b.is_float) {
      double x = a.is_float
                     ? a.d
                     : (const_type_unsigned(a.type) ? (double)(uint64_t)a.i
                                                    : (double)a.i);
      double y = b.is_float
                     ? b.d
                     : (const_type_unsigned(b.type) ? (double)(uint64_t)b.i
                                                    : (double)b.i);
      if (!(flags & CONST_ALLOW_FLOAT))
        return const_fail(bad, node);
      if (const_op_is(bop, "add", "+")) {
        out->is_float = 1;
        out->d = const_round_float(node->type, x + y);
      } else if (const_op_is(bop, "sub", "-")) {
        out->is_float = 1;
        out->d = const_round_float(node->type, x - y);
      } else if (const_op_is(bop, "mul", "*")) {
        out->is_float = 1;
        out->d = const_round_float(node->type, x * y);
      } else if (const_op_is(bop, "div", "/")) {
        if (y == 0.0)
          return const_fail(bad, node);
        out->is_float = 1;
        out->d = const_round_float(node->type, x / y);
      } else if (const_op_is(bop, "eq", "==")) {
        out->i = x == y;
      } else if (const_op_is(bop, "ne", "!=")) {
        out->i = x != y;
      } else if (const_op_is(bop, "lt", "<")) {
        out->i = x < y;
      } else if (const_op_is(bop, "le", "<=")) {
        out->i = x <= y;
      } else if (const_op_is(bop, "gt", ">")) {
        out->i = x > y;
      } else if (const_op_is(bop, "ge", ">=")) {
        out->i = x >= y;
      } else {
        return const_fail(bad, node);
      }
      out->type = node->type;
      return 1;
    }
    {
      const Type *optype = node->op_type ? node->op_type : node->type;
      const Type *result_type = node->type ? node->type : optype;
      uint64_t ua = (uint64_t)a.i;
      uint64_t ub = (uint64_t)b.i;
      int uns = const_type_unsigned(optype);
      if (const_op_is(bop, "add", "+")) {
        out->i = const_normalize_int(result_type, ua + ub);
      } else if (const_op_is(bop, "sub", "-")) {
        out->i = const_normalize_int(result_type, ua - ub);
      } else if (const_op_is(bop, "mul", "*")) {
        out->i = const_normalize_int(result_type, ua * ub);
      } else if (const_op_is(bop, "div", "/") || const_op_is(bop, "mod", "%")) {
        int is_mod = const_op_is(bop, "mod", "%");
        if (b.i == 0)
          return const_fail(bad, node);
        if (uns) {
          uint64_t q = ua / ub;
          out->i = const_normalize_int(result_type, is_mod ? ua % ub : q);
        } else if (a.i == INT64_MIN && b.i == -1) {
          out->i = const_normalize_int(result_type,
                                       is_mod ? 0 : (uint64_t)INT64_MIN);
        } else {
          int64_t q = a.i / b.i;
          out->i = const_normalize_int(
              result_type, is_mod ? (uint64_t)(a.i % b.i) : (uint64_t)q);
        }
      } else if (const_op_is(bop, "and", "&")) {
        out->i = const_normalize_int(result_type, ua & ub);
      } else if (const_op_is(bop, "or", "|")) {
        out->i = const_normalize_int(result_type, ua | ub);
      } else if (const_op_is(bop, "xor", "^")) {
        out->i = const_normalize_int(result_type, ua ^ ub);
      } else if (const_op_is(bop, "shl", "<<") ||
                 const_op_is(bop, "shr", ">>")) {
        int left = const_op_is(bop, "shl", "<<");
        if (flags & CONST_STRICT_SHIFTS) {
          if (!const_shift_fits(node, optype, a.i, b.i, left, &out->i, bad))
            return 0;
        } else {
          int count = (int)(b.i & 63);
          if (left) {
            out->i = const_normalize_int(result_type, ua << count);
          } else if (uns) {
            out->i = const_normalize_int(result_type, ua >> count);
          } else {
            out->i = const_normalize_int(result_type, (uint64_t)(a.i >> count));
          }
        }
      } else if (const_op_is(bop, "eq", "==") || const_op_is(bop, "ne", "!=") ||
                 const_op_is(bop, "lt", "<") || const_op_is(bop, "le", "<=") ||
                 const_op_is(bop, "gt", ">") || const_op_is(bop, "ge", ">=")) {
        int less, equal;
        if (uns) {
          less = ua < ub;
          equal = ua == ub;
        } else {
          less = a.i < b.i;
          equal = a.i == b.i;
        }
        if (const_op_is(bop, "eq", "=="))
          out->i = equal;
        else if (const_op_is(bop, "ne", "!="))
          out->i = !equal;
        else if (const_op_is(bop, "lt", "<"))
          out->i = less;
        else if (const_op_is(bop, "le", "<="))
          out->i = less || equal;
        else if (const_op_is(bop, "gt", ">"))
          out->i = !less && !equal;
        else
          out->i = !less;
      } else {
        return const_fail(bad, node);
      }
      out->type = node->type;
      out->is_float = 0;
      return 1;
    }
  }
  case NODE_TERNARY: {
    ConstValue cond;
    if (!node->c.cond || !node->c.ifnode || !node->c.elnode)
      return const_fail(bad, node);
    if (!const_eval_node(node->c.cond, resolver, flags, &cond, bad))
      return 0;
    if (flags & CONST_TERNARY_SHORT) {
      const Node *arm = (cond.is_float ? (cond.d != 0.0) : (cond.i != 0))
                            ? node->c.ifnode
                            : node->c.elnode;
      return const_eval_node(arm, resolver, flags, out, bad);
    } else {
      ConstValue tv, ev;
      if (!const_eval_node(node->c.ifnode, resolver, flags, &tv, bad))
        return 0;
      if (!const_eval_node(node->c.elnode, resolver, flags, &ev, bad))
        return 0;
      *out =
          cond.is_float ? (cond.d != 0.0 ? tv : ev) : (cond.i != 0 ? tv : ev);
      return 1;
    }
  }
  default:
    return const_fail(bad, node);
  }
}

static int const_eval_node(const Node *node, const ConstResolver *resolver,
                           unsigned flags, ConstValue *out, const Node **bad) {
  if (!const_eval_raw(node, resolver, flags, out, bad))
    return 0;
  if (!node)
    return const_fail(bad, node);
  if (node->conv_kind == SEM_CONV_NONE)
    return 1;
  if (node->conv_kind == SEM_CONV_VALUE) {
    if (!node->conv_type)
      return const_fail(bad, node);
    return const_convert(out, node->type, node->conv_type, flags, bad, node);
  }
  if (node->conv_kind == SEM_CONV_TRUTH) {
    int truth = const_is_zero(out) ? 0 : 1;
    out->is_float = 0;
    out->i = truth;
    out->type = node->conv_type ? node->conv_type : pred_int;
    return 1;
  }
  return const_fail(bad, node);
}

int const_eval_value(const Node *node, const ConstResolver *resolver,
                     unsigned flags, ConstValue *out, const Node **bad) {
  const Node *local_bad = NULL;
  ConstValue value;
  if (bad)
    *bad = NULL;
  if (!out)
    return 0;
  if (!const_eval_node(node, resolver, flags, &value, &local_bad)) {
    if (bad)
      *bad = local_bad ? local_bad : node;
    return 0;
  }
  *out = value;
  return 1;
}

int const_eval_int(const Node *node, const ConstResolver *resolver,
                   unsigned flags, int64_t *out, const Node **bad) {
  ConstValue value;
  const Node *local_bad = NULL;
  if (!out)
    return 0;
  if (!const_eval_value(node, resolver, flags, &value, &local_bad)) {
    if (bad)
      *bad = local_bad;
    return 0;
  }
  if (value.is_float)
    return const_fail(bad, local_bad ? local_bad : node);
  *out = value.i;
  return 1;
}

int const_eval_double(const Node *node, const ConstResolver *resolver,
                      unsigned flags, double *out, const Node **bad) {
  ConstValue value;
  const Node *local_bad = NULL;
  if (!out)
    return 0;
  if (!const_eval_value(node, resolver, flags | CONST_ALLOW_FLOAT, &value,
                        &local_bad)) {
    if (bad)
      *bad = local_bad;
    return 0;
  }
  if (value.is_float) {
    *out = value.d;
  } else if (const_type_unsigned(value.type)) {
    *out = (double)(uint64_t)value.i;
  } else {
    *out = (double)value.i;
  }
  return 1;
}
