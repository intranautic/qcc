#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/literal.h"
#include "qcc/token.h"

static void test_char_decode(void) {
  int64_t value = 0;
  assert(literal_decode_char("'A'", &value) == LITERAL_OK);
  assert(value == 65);
  assert(literal_decode_char("'\\n'", &value) == LITERAL_OK);
  assert(value == '\n');
  assert(literal_decode_char("'AB'", &value) == LITERAL_OK);
  assert(value == 0x4142);
  assert(literal_decode_char("L'\\x41'", &value) == LITERAL_OK);
  assert(value == 0x41);
  assert(literal_decode_char("''", &value) == LITERAL_ERR_EMPTY);
  assert(literal_decode_char("'\\q'", &value) == LITERAL_ERR_ESCAPE);
  assert(literal_decode_char("'a", &value) == LITERAL_ERR_UNTERMINATED);
}

static void test_string_decode(void) {
  DecodedString decoded;
  assert(literal_decode_string("\"a\\n\"", &decoded) == LITERAL_OK);
  assert(!decoded.wide);
  assert(decoded.units == 2 && decoded.bytes == 2);
  assert(decoded.data[0] == 'a' && decoded.data[1] == '\n');
  assert(decoded.data[2] == 0);
  literal_decoded_string_free(&decoded);

  assert(literal_decode_string("L\"A\\u0042\\x43\"", &decoded) == LITERAL_OK);
  assert(decoded.wide);
  assert(decoded.units == 3 && decoded.bytes == 12);
  assert(decoded.data[0] == 'A' && decoded.data[4] == 'B' &&
         decoded.data[8] == 'C');
  assert(decoded.data[12] == 0);
  literal_decoded_string_free(&decoded);

  assert(literal_decode_string("\"\\u0041\"", &decoded) ==
         LITERAL_ERR_INVALID);
}

/* Adjacent literals join at spelling level; a digit run from the first
 * member's hex or octal escape must not eat the second member's leading
 * hex digits (C99 6.4.5: each literal's escapes fold within that literal). */
static void test_string_concat_escape_boundary(void) {
  Token **toks = malloc(2 * sizeof(Token *));
  DecodedString decoded;

  assert(toks);
  toks[0] = token_create_pp(TOKEN_PP_STRING, "\"\\x7f\"", 6);
  toks[1] = token_create_pp(TOKEN_PP_STRING, "\"ELF\"", 5);
  assert(toks[0] && toks[1]);
  assert(literal_convert(toks, 2, NULL) == 0);
  assert(toks[0] && !toks[1]);
  assert(literal_decode_string(toks[0]->spelling, &decoded) == LITERAL_OK);
  assert(decoded.units == 4 && decoded.bytes == 4);
  assert(decoded.data[0] == 0x7f && decoded.data[1] == 0x45 &&
         decoded.data[2] == 0x4c && decoded.data[3] == 0x46);
  assert(decoded.data[4] == 0);
  literal_decoded_string_free(&decoded);
  token_destroy(toks[0]);

  /* octal escape followed by an octal digit run */
  toks[0] = token_create_pp(TOKEN_PP_STRING, "\"\\10\"", 5);
  toks[1] = token_create_pp(TOKEN_PP_STRING, "\"789\"", 5);
  assert(toks[0] && toks[1]);
  assert(literal_convert(toks, 2, NULL) == 0);
  assert(literal_decode_string(toks[0]->spelling, &decoded) == LITERAL_OK);
  assert(decoded.units == 4 && decoded.bytes == 4);
  assert(decoded.data[0] == 0x08 && decoded.data[1] == '7' &&
         decoded.data[2] == '8' && decoded.data[3] == '9');
  literal_decoded_string_free(&decoded);
  token_destroy(toks[0]);

  /* a closed hex run keeps the plain-character append unchanged */
  toks[0] = token_create_pp(TOKEN_PP_STRING, "\"\\x7fz\"", 7);
  toks[1] = token_create_pp(TOKEN_PP_STRING, "\"ef\"", 4);
  assert(toks[0] && toks[1]);
  assert(literal_convert(toks, 2, NULL) == 0);
  assert(literal_decode_string(toks[0]->spelling, &decoded) == LITERAL_OK);
  assert(decoded.units == 4 && decoded.bytes == 4);
  assert(decoded.data[0] == 0x7f && decoded.data[1] == 'z' &&
         decoded.data[2] == 'e' && decoded.data[3] == 'f');
  literal_decoded_string_free(&decoded);
  token_destroy(toks[0]);

  /* wide prefix: the guard still applies across a prefix change */
  toks[0] = token_create_pp(TOKEN_PP_STRING, "L\"\\x7f\"", 7);
  toks[1] = token_create_pp(TOKEN_PP_STRING, "\"ELF\"", 5);
  assert(toks[0] && toks[1]);
  assert(literal_convert(toks, 2, NULL) == 0);
  assert(toks[0] && !toks[1]);
  assert(literal_decode_string(toks[0]->spelling, &decoded) == LITERAL_OK);
  assert(decoded.units == 4 && decoded.bytes == 16);
  assert(decoded.data[0] == 0x7f && decoded.data[4] == 0x45 &&
         decoded.data[8] == 0x4c && decoded.data[12] == 0x46);
  literal_decoded_string_free(&decoded);
  token_destroy(toks[0]);

  /* a chain recomputes the open run over the joined interior, so a
   * re-escaped member terminates the greedy hex fold at the boundary */
  {
    Token **chain = malloc(3 * sizeof(Token *));
    assert(chain);
    chain[0] = token_create_pp(TOKEN_PP_STRING, "\"\\x7f\"", 6);
    chain[1] = token_create_pp(TOKEN_PP_STRING, "\"E\"", 3);
    chain[2] = token_create_pp(TOKEN_PP_STRING, "\"4\"", 3);
    assert(chain[0] && chain[1] && chain[2]);
    assert(literal_convert(chain, 3, NULL) == 0);
    assert(chain[0] && !chain[1] && !chain[2]);
    assert(literal_decode_string(chain[0]->spelling, &decoded) == LITERAL_OK);
    assert(decoded.units == 3 && decoded.bytes == 3);
    assert(decoded.data[0] == 0x7f && decoded.data[1] == 0x45 &&
           decoded.data[2] == 0x34);
    literal_decoded_string_free(&decoded);
    token_destroy(chain[0]);
    free(chain);
  }

  free(toks);
}

static void test_int_parse(void) {
  LiteralIntInfo info;
  int is_float = 0, is_long = 0;

  assert(literal_parse_int("123", &info) == LITERAL_INT_OK);
  assert(info.value == 123 && info.decimal && !info.unsigned_suffix &&
         info.longs == 0);
  assert(literal_parse_int("0x10", &info) == LITERAL_INT_OK);
  assert(info.value == 16 && !info.decimal);
  assert(literal_parse_int("077", &info) == LITERAL_INT_OK);
  assert(info.value == 63 && !info.decimal);
  assert(literal_parse_int("0", &info) == LITERAL_INT_OK);
  assert(info.value == 0 && info.decimal);
  assert(literal_parse_int("42ULL", &info) == LITERAL_INT_OK);
  assert(info.value == 42 && info.unsigned_suffix && info.longs == 2);
  assert(literal_parse_int("1lL", &info) == LITERAL_INT_INVALID);
  assert(literal_parse_int("1f", &info) == LITERAL_INT_FLOAT);
  assert(literal_parse_int("999999999999999999999999", &info) ==
         LITERAL_INT_TOO_LARGE);

  assert(literal_classify_float_spelling("1.5f", &is_float, &is_long) == 1);
  assert(is_float && !is_long);
  assert(literal_classify_float_spelling("3", &is_float, &is_long) == 0);
  {
    double d = 0;
    assert(literal_parse_float("1.5f", &d) == 0 && d == 1.5);
  }
}

static void test_const_eval(void) {
  Token lnum = {0}, rnum = {0};
  Token op = {0};
  Token shift_op = {0};
  Node lhs = {0}, rhs = {0}, node = {0};
  Type int_type = { .kind = TYPE_INTEGER, .sign = 1, .size = 4, .align = 4 };
  Type long_type = { .kind = TYPE_INTEGER, .sign = 1, .size = 8, .align = 8 };
  int64_t out = 0;
  const Node *bad = NULL;

  lnum.cclass = TOKEN_CLASS_NUMBER;
  lnum.spelling = "2147483647";
  lhs.kind = NODE_CONST;
  lhs.v.value = &lnum;
  lhs.type = &int_type;
  rnum.cclass = TOKEN_CLASS_NUMBER;
  rnum.spelling = "1";
  rhs.kind = NODE_CONST;
  rhs.v.value = &rnum;
  rhs.type = &int_type;
  op.spelling = "+";
  node.kind = NODE_BINARY;
  node.e.op = &op;
  node.e.lhs = &lhs;
  node.e.rhs = &rhs;
  node.type = &int_type;
  node.op_type = &int_type;
  assert(const_eval_int(&node, NULL, 0, &out, &bad));
  assert(out == -2147483647 - 1);

  /* Strict shifts reject an out-of-width count; permissive folding masks it. */
  shift_op.spelling = "<<";
  node.e.op = &shift_op;
  node.op_type = &int_type;
  assert(!const_eval_int(&node, NULL, CONST_STRICT_SHIFTS, &out, &bad));
  assert(bad == &node);
  assert(const_eval_int(&node, NULL, 0, &out, &bad));

  /* Conversion annotations apply to the node that carries them. */
  rhs.conv_kind = SEM_CONV_VALUE;
  rhs.conv_type = &long_type;
  rhs.type = &int_type;
  assert(const_eval_int(&rhs, NULL, 0, &out, &bad));
  assert(out == 1);
}

int main(void) {
  test_char_decode();
  test_string_decode();
  test_string_concat_escape_boundary();
  test_int_parse();
  test_const_eval();
  return 0;
}
