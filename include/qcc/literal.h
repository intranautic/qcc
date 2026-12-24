#ifndef LITERAL_H_
#define LITERAL_H_

#include <stddef.h>
#include <stdint.h>

#include "qcc/ast.h"
#include "qcc/source.h"
#include "qcc/token.h"

/* Literal spelling conversion and scalar constant evaluation.  This is the
 * one module that knows how C literal spellings decode and how typed scalar
 * constants fold; callers supply their own symbol/type lookup at the seam. */

enum {
  LITERAL_OK = 0,
  LITERAL_ERR_INVALID = -1,
  LITERAL_ERR_EMPTY = -2,
  LITERAL_ERR_UNTERMINATED = -3,
  LITERAL_ERR_ESCAPE = -4
};

int literal_decode_char(const char *spelling, int64_t *out);

typedef struct {
  unsigned char *data;
  size_t bytes;
  size_t units;
  int wide;
} DecodedString;

int literal_decode_string(const char *spelling, DecodedString *out);
void literal_decoded_string_free(DecodedString *value);

typedef struct {
  unsigned long long value;
  int decimal;
  int longs;
  int unsigned_suffix;
} LiteralIntInfo;

enum {
  LITERAL_INT_OK = 0,
  LITERAL_INT_TOO_LARGE = 1,
  LITERAL_INT_FLOAT = 2,
  LITERAL_INT_INVALID = 3
};

int literal_parse_int(const char *spelling, LiteralIntInfo *out);
int literal_classify_float_spelling(const char *spelling, int *is_float,
                                    int *is_long);
int literal_parse_float(const char *spelling, double *out);
int literal_parse_int_value(const char *spelling, int64_t *out);

/* Literal validation and adjacent string concatenation (lexical phase 7). */
int literal_convert(Token **toks, size_t count, Source *source);

typedef struct {
  int is_float;
  int64_t i;
  double d;
  const Type *type;
} ConstValue;

typedef struct {
  void *ctx;
  int (*ident)(void *ctx, const Node *node, int64_t *out);
  const Type *(*sizeof_type)(void *ctx, const Node *node);
} ConstResolver;

enum {
  CONST_ALLOW_CASTS = 1u << 0,
  CONST_ALLOW_COMMA = 1u << 1,
  CONST_LC_SHORT = 1u << 2,
  CONST_TERNARY_SHORT = 1u << 3,
  CONST_STRICT_SHIFTS = 1u << 4,
  CONST_ALLOW_FLOAT = 1u << 5
};

int const_eval_value(const Node *node, const ConstResolver *resolver,
                     unsigned flags, ConstValue *out, const Node **bad);
int const_eval_int(const Node *node, const ConstResolver *resolver,
                   unsigned flags, int64_t *out, const Node **bad);
int const_eval_double(const Node *node, const ConstResolver *resolver,
                      unsigned flags, double *out, const Node **bad);

#endif
