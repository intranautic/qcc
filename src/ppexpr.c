/*
 * Controlling-expression evaluation for #if/#elif (C99 6.10.1p4): a
 * recursive-descent evaluator over the already macro-expanded tokens of
 * the directive line.  Integer constants and `defined` are the operands;
 * every other identifier evaluates to 0.  Arithmetic runs in long and
 * unsigned long with the usual conversions.  &&, || and ?: short-circuit,
 * but the skipped arm is still parsed, so malformed tokens are diagnosed
 * even where gcc would never evaluate them.
 */

#include <stdbool.h>
#include <limits.h>
#include <string.h>

#include "qcc/preprocess.h"

typedef struct {
  unsigned long u;   /* the wrapped value */
  bool is_unsigned;  /* participates unsigned in the usual conversions */
} PpValue;

typedef struct {
  Lexer* lexer;
  Source* source;
  Token** toks;
  size_t count;
  size_t pos;
} PpEval;

static int parse_conditional(PpEval* e, bool eval, PpValue* out);

static bool punct(const Token* tok, const char* spelling) {
  return tok->kind == TOKEN_PP_PUNCTUATOR && !strcmp(tok->spelling, spelling);
}

static PpValue make_value(unsigned long u, bool is_unsigned) {
  PpValue value;
  value.u = u;
  value.is_unsigned = is_unsigned;
  return value;
}

/*
 * Parse an integer constant per C99 6.4.4.1: decimal/octal/hex digits
 * with an optional u/U and l/L (also ll/LL) suffix in any order.  An
 * unsuffixed octal or hex constant that no longer fits a signed long
 * becomes unsigned long; a decimal one stays signed (6.4.4.1p5).
 * Returns 0 with *out set, a positive status otherwise.
 */
static int parse_integer(PpEval* e, const Token* tok, PpValue* out) {
  const char* s = tok->spelling;
  size_t i = 0;
  int hex = 0;
  /* a lone "0" is a decimal constant written in octal form */
  bool decimal = !(s[0] == '0' && s[1] != '\0');

  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    hex = 1;
    i = 2;
  } else if (s[0] == '0') {
    i = 1;
  }
  unsigned base = hex ? 16u : (decimal ? 10u : 8u);

  unsigned long value = 0;
  size_t seen = 0;
  for (; s[i]; ++i) {
    char c = s[i];
    unsigned long d;
    if (c >= '0' && c <= '9')
      d = (unsigned long)(c - '0');
    else if (hex && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
      d = (unsigned long)((c | 32) - 'a') + 10;
    else
      break;
    if (!hex && !decimal && d > 7)
      goto invalid; /* 8 and 9 are not octal digits */
    if (value > (ULONG_MAX - d) / base)
      return pp_located_error(e->source, tok, "integer constant too large");
    value = value * base + d;
    ++seen;
  }
  if (!seen && hex)
    goto invalid; /* "0x" with no digits; a leading 0 is itself a digit */

  bool u_suffix = false;
  int l_count = 0;
  char l_case = 0;
  for (; s[i]; ++i) {
    char c = s[i];
    if (c == 'u' || c == 'U') {
      if (u_suffix)
        goto invalid;
      u_suffix = true;
    } else if (c == 'l' || c == 'L') {
      if (l_count == 0)
        l_case = c;
      else if (l_count >= 2 || c != l_case)
        goto invalid; /* ll must repeat the same case */
      ++l_count;
    } else
      goto invalid;
  }

  *out = make_value(value,
    u_suffix || (!decimal && value > (unsigned long)LONG_MAX));
  return 0;

invalid:
  /* anything with a floating shape earns the floating diagnostic */
  for (const char* p = s; *p; ++p)
    if (*p == '.' || *p == 'e' || *p == 'E' || *p == 'p' || *p == 'P'
      || *p == 'f' || *p == 'F')
      return pp_located_error(e->source, tok,
        "floating constant in controlling expression");
  return pp_located_error(e->source, tok,
    "invalid integer constant in controlling expression");
}

/*
 * `defined X` and `defined(X)` (6.10.1p1): the operand was protected from
 * macro expansion by the caller, so its spelling is looked up verbatim.
 */
static int parse_defined(PpEval* e, const Token* at, PpValue* out) {
  const Token* name = NULL;

  if (e->pos < e->count && e->toks[e->pos]->kind == TOKEN_PP_IDENTIFIER) {
    name = e->toks[e->pos];
    e->pos += 1;
  } else if (e->pos + 2 < e->count && punct(e->toks[e->pos], "(")
    && e->toks[e->pos + 1]->kind == TOKEN_PP_IDENTIFIER
    && punct(e->toks[e->pos + 2], ")")) {
    name = e->toks[e->pos + 1];
    e->pos += 3;
  }
  if (!name)
    return pp_located_error(e->source, at,
      "operator 'defined' requires an identifier");
  /* a predefined name has no table entry but counts as defined (6.10.8) */
  *out = make_value(
    macro_table_find(e->lexer->pp_macros, name->spelling) != NULL
      || pp_is_predefined_name(name->spelling),
    false);
  return 0;
}

static int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int parse_character(PpEval* e, const Token* tok, PpValue* out) {
  const char* s = tok->spelling;
  size_t i = 0, n = strlen(s);
  int wide = 0;
  unsigned long value = 0;
  size_t count = 0;
  if (i < n && s[i] == 'L') { wide = 1; i++; }
  if (i >= n || s[i] != '\'')
    return pp_located_error(e->source, tok,
      "invalid character constant in controlling expression");
  i++;
  if (i >= n || s[i] == '\'')
    return pp_located_error(e->source, tok,
      "empty character constant in controlling expression");
  while (i < n && s[i] != '\'') {
    unsigned long ch;
    if (s[i] == '\\') {
      i++;
      if (i >= n)
        return pp_located_error(e->source, tok,
          "invalid escape in character constant");
      char c = s[i++];
      switch (c) {
      case 'n': ch = '\n'; break;
      case 't': ch = '\t'; break;
      case 'r': ch = '\r'; break;
      case 'v': ch = '\v'; break;
      case 'f': ch = '\f'; break;
      case 'a': ch = '\a'; break;
      case 'b': ch = '\b'; break;
      case '\\': ch = '\\'; break;
      case '\'': ch = '\''; break;
      case '"': ch = '"'; break;
      case '?': ch = '?'; break;
      case 'x': {
        int d, any = 0;
        ch = 0;
        while (i < n && (d = hex_digit(s[i])) >= 0) {
          ch = (ch << 4) | (unsigned long)d;
          i++;
          any = 1;
        }
        if (!any)
          return pp_located_error(e->source, tok,
            "invalid escape in character constant");
        break;
      }
      default:
        if (c >= '0' && c <= '7') {
          int digits = 1;
          ch = (unsigned long)(c - '0');
          while (digits < 3 && i < n && s[i] >= '0' && s[i] <= '7') {
            ch = (ch << 3) | (unsigned long)(s[i] - '0');
            i++;
            digits++;
          }
        } else {
          return pp_located_error(e->source, tok,
            "invalid escape in character constant");
        }
        break;
      }
    } else {
      ch = (unsigned char)s[i++];
    }
    if (!wide && !count && ch > 127)
      ch = (unsigned long)(long)(signed char)(unsigned char)ch;
    value = (value << 8) | (ch & 0xffu);
    count++;
  }
  if (i >= n || s[i] != '\'')
    return pp_located_error(e->source, tok,
      "unterminated character constant in controlling expression");
  *out = make_value(value, false);
  return 0;
}

static int parse_primary(PpEval* e, bool eval, PpValue* out) {
  (void)eval;
  if (e->pos >= e->count)
    return pp_located_error(e->source, e->toks[e->count - 1],
      "missing operand in controlling expression");
  const Token* tok = e->toks[e->pos];

  if (tok->kind == TOKEN_PP_NUMBER) {
    e->pos += 1;
    return parse_integer(e, tok, out);
  }
  if (tok->kind == TOKEN_PP_IDENTIFIER) {
    e->pos += 1;
    if (!strcmp(tok->spelling, "defined"))
      return parse_defined(e, tok, out);
    /* every other identifier evaluates to 0 (6.10.1p4) */
    *out = make_value(0, false);
    return 0;
  }
  if (punct(tok, "(")) {
    e->pos += 1;
    int status = parse_conditional(e, eval, out);
    if (status != 0)
      return status;
    if (e->pos >= e->count || !punct(e->toks[e->pos], ")"))
      return pp_located_error(e->source, tok,
        "missing ')' in controlling expression");
    e->pos += 1;
    return 0;
  }
  if (tok->kind == TOKEN_PP_CHARACTER) {
    e->pos += 1;
    return parse_character(e, tok, out);
  }
  return pp_located_error(e->source, tok,
    "invalid token in controlling expression");
}

static int parse_unary(PpEval* e, bool eval, PpValue* out) {
  if (e->pos < e->count) {
    const Token* tok = e->toks[e->pos];
    if (punct(tok, "+")) {
      e->pos += 1;
      return parse_unary(e, eval, out);
    }
    if (punct(tok, "-")) {
      e->pos += 1;
      int status = parse_unary(e, eval, out);
      if (status != 0)
        return status;
      out->u = 0ul - out->u;
      return 0;
    }
    if (punct(tok, "~")) {
      e->pos += 1;
      int status = parse_unary(e, eval, out);
      if (status != 0)
        return status;
      out->u = ~out->u;
      return 0;
    }
    if (punct(tok, "!")) {
      e->pos += 1;
      int status = parse_unary(e, eval, out);
      if (status != 0)
        return status;
      *out = make_value(out->u == 0, false);
      return 0;
    }
  }
  return parse_primary(e, eval, out);
}

static int parse_multiplicative(PpEval* e, bool eval, PpValue* out) {
  int status = parse_unary(e, eval, out);
  if (status != 0)
    return status;
  for (;;) {
    if (e->pos >= e->count)
      return 0;
    const Token* tok = e->toks[e->pos];
    char op = 0;
    if (punct(tok, "*"))
      op = '*';
    else if (punct(tok, "/"))
      op = '/';
    else if (punct(tok, "%"))
      op = '%';
    else
      return 0;
    e->pos += 1;
    PpValue right;
    status = parse_unary(e, eval, &right);
    if (status != 0)
      return status;
    out->is_unsigned = out->is_unsigned || right.is_unsigned;
    if (op == '*')
      out->u = out->u * right.u;
    else {
      if (right.u == 0) {
        if (eval)
          return pp_located_error(e->source, tok,
            "division by zero in controlling expression");
        out->u = 0;
      } else
        out->u = op == '/' ? out->u / right.u : out->u % right.u;
      /* LONG_MIN / -1 wraps, which the unsigned division provides */
    }
  }
}

static int parse_additive(PpEval* e, bool eval, PpValue* out) {
  int status = parse_multiplicative(e, eval, out);
  if (status != 0)
    return status;
  for (;;) {
    if (e->pos >= e->count)
      return 0;
    const Token* tok = e->toks[e->pos];
    char op = 0;
    if (punct(tok, "+"))
      op = '+';
    else if (punct(tok, "-"))
      op = '-';
    else
      return 0;
    e->pos += 1;
    PpValue right;
    status = parse_multiplicative(e, eval, &right);
    if (status != 0)
      return status;
    out->u = op == '+' ? out->u + right.u : out->u - right.u;
    out->is_unsigned = out->is_unsigned || right.is_unsigned;
  }
}

static int parse_shift(PpEval* e, bool eval, PpValue* out) {
  int status = parse_additive(e, eval, out);
  if (status != 0)
    return status;
  for (;;) {
    if (e->pos >= e->count)
      return 0;
    const Token* tok = e->toks[e->pos];
    bool left = punct(tok, "<<");
    if (!left && !punct(tok, ">>"))
      return 0;
    e->pos += 1;
    PpValue right;
    status = parse_additive(e, eval, &right);
    if (status != 0)
      return status;
    if (eval && right.u >= 64)
      return pp_located_error(e->source, tok,
        "shift amount out of range");
    if (left)
      out->u = eval ? out->u << right.u : 0;
    else
      out->u = (eval && !out->is_unsigned)
        ? (unsigned long)((long)out->u >> (long)right.u)
        : (eval ? out->u >> right.u : 0);
  }
}

/* comparisons convert to unsigned when either side is unsigned */
static int parse_relational(PpEval* e, bool eval, PpValue* out) {
  int status = parse_shift(e, eval, out);
  if (status != 0)
    return status;
  for (;;) {
    if (e->pos >= e->count)
      return 0;
    const Token* tok = e->toks[e->pos];
    const char* op = NULL;
    if (punct(tok, "<"))
      op = "<";
    else if (punct(tok, ">"))
      op = ">";
    else if (punct(tok, "<="))
      op = "<=";
    else if (punct(tok, ">="))
      op = ">=";
    else
      return 0;
    e->pos += 1;
    PpValue right;
    status = parse_shift(e, eval, &right);
    if (status != 0)
      return status;
    bool either_unsigned = out->is_unsigned || right.is_unsigned;
    unsigned long a = out->u, b = right.u;
    bool result;
    if (!strcmp(op, "<"))
      result = either_unsigned ? a < b : (long)a < (long)b;
    else if (!strcmp(op, ">"))
      result = either_unsigned ? a > b : (long)a > (long)b;
    else if (!strcmp(op, "<="))
      result = either_unsigned ? a <= b : (long)a <= (long)b;
    else
      result = either_unsigned ? a >= b : (long)a >= (long)b;
    *out = make_value(result, false);
  }
}

static int parse_equality(PpEval* e, bool eval, PpValue* out) {
  int status = parse_relational(e, eval, out);
  if (status != 0)
    return status;
  for (;;) {
    if (e->pos >= e->count)
      return 0;
    const Token* tok = e->toks[e->pos];
    bool negate = punct(tok, "!=");
    if (!negate && !punct(tok, "=="))
      return 0;
    e->pos += 1;
    PpValue right;
    status = parse_relational(e, eval, &right);
    if (status != 0)
      return status;
    bool either_unsigned = out->is_unsigned || right.is_unsigned;
    bool equal = either_unsigned ? out->u == right.u
      : (long)out->u == (long)right.u;
    *out = make_value(negate ? !equal : equal, false);
  }
}

static int parse_bit_and(PpEval* e, bool eval, PpValue* out) {
  int status = parse_equality(e, eval, out);
  if (status != 0)
    return status;
  while (e->pos < e->count && punct(e->toks[e->pos], "&")) {
    e->pos += 1;
    PpValue right;
    status = parse_equality(e, eval, &right);
    if (status != 0)
      return status;
    out->u &= right.u;
    out->is_unsigned = out->is_unsigned || right.is_unsigned;
  }
  return 0;
}

static int parse_bit_xor(PpEval* e, bool eval, PpValue* out) {
  int status = parse_bit_and(e, eval, out);
  if (status != 0)
    return status;
  while (e->pos < e->count && punct(e->toks[e->pos], "^")) {
    e->pos += 1;
    PpValue right;
    status = parse_bit_and(e, eval, &right);
    if (status != 0)
      return status;
    out->u ^= right.u;
    out->is_unsigned = out->is_unsigned || right.is_unsigned;
  }
  return 0;
}

static int parse_bit_or(PpEval* e, bool eval, PpValue* out) {
  int status = parse_bit_xor(e, eval, out);
  if (status != 0)
    return status;
  while (e->pos < e->count && punct(e->toks[e->pos], "|")) {
    e->pos += 1;
    PpValue right;
    status = parse_bit_xor(e, eval, &right);
    if (status != 0)
      return status;
    out->u |= right.u;
    out->is_unsigned = out->is_unsigned || right.is_unsigned;
  }
  return 0;
}

static int parse_logical_and(PpEval* e, bool eval, PpValue* out) {
  int status = parse_bit_or(e, eval, out);
  if (status != 0)
    return status;
  bool value = out->u != 0;
  int seen = 0;
  while (e->pos < e->count && punct(e->toks[e->pos], "&&")) {
    e->pos += 1;
    PpValue right;
    seen = 1;
    /* the right side is parsed but not evaluated once the answer is no */
    status = parse_bit_or(e, eval && value, &right);
    if (status != 0)
      return status;
    value = value && right.u != 0;
  }
  if (seen)
    *out = make_value(value, false);
  return 0;
}

static int parse_logical_or(PpEval* e, bool eval, PpValue* out) {
  int status = parse_logical_and(e, eval, out);
  if (status != 0)
    return status;
  bool value = out->u != 0;
  int seen = 0;
  while (e->pos < e->count && punct(e->toks[e->pos], "||")) {
    e->pos += 1;
    PpValue right;
    seen = 1;
    status = parse_logical_and(e, eval && !value, &right);
    if (status != 0)
      return status;
    value = value || right.u != 0;
  }
  if (seen)
    *out = make_value(value, false);
  return 0;
}

static int parse_conditional(PpEval* e, bool eval, PpValue* out) {
  int status = parse_logical_or(e, eval, out);
  if (status != 0)
    return status;
  if (e->pos >= e->count || !punct(e->toks[e->pos], "?"))
    return 0;
  const Token* question = e->toks[e->pos];
  e->pos += 1;

  PpValue taken;
  status = parse_conditional(e, eval && out->u != 0, &taken);
  if (status != 0)
    return status;
  if (e->pos >= e->count || !punct(e->toks[e->pos], ":"))
    return pp_located_error(e->source, question,
      "missing ':' in controlling expression");
  e->pos += 1;
  PpValue other;
  status = parse_conditional(e, eval && out->u == 0, &other);
  if (status != 0)
    return status;

  *out = out->u != 0 ? taken : other;
  /* the usual conversions apply between the two arms (6.5.15p5) */
  out->is_unsigned = taken.is_unsigned || other.is_unsigned;
  return 0;
}

int ppexpr_eval(Lexer* lexer, Token** toks, size_t count, long* out) {
  if (!lexer || !lexer->pp_source || !toks || !out || count == 0)
    return -1;

  PpEval e;
  e.lexer = lexer;
  e.source = lexer->pp_source;
  e.toks = toks;
  e.count = count;
  e.pos = 0;

  PpValue value;
  int status = parse_conditional(&e, true, &value);
  if (status != 0)
    return status;
  if (e.pos < count)
    return pp_located_error(e.source, toks[e.pos],
      "trailing tokens in controlling expression");
  *out = (long)value.u;
  return 0;
}
