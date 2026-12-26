#include <assert.h>
#include <string.h>

#include "qcc/token.h"

int main(void) {
  Token* token;
  Token* copy;
  Token* created;

  assert(strcmp(token_ppname(TOKEN_PP_IDENTIFIER), "ident") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_NUMBER), "number") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_CHARACTER), "char") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_STRING), "string") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_PUNCTUATOR), "punct") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_NEWLINE), "newline") == 0);
  assert(strcmp(token_ppname(TOKEN_PP_OTHER), "other") == 0);
  assert(strcmp(token_tostring(TOKEN_ADD), "TOKEN_ADD") == 0);
  assert(strcmp(token_ppname(TOKEN_ADD), "TOKEN_ADD") == 0);

  assert(strcmp(token_classname(TOKEN_CLASS_NONE), "none") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_IDENT), "ident") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_NUMBER), "number") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_CHAR), "char") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_STRING), "string") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_PUNCT), "punct") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_NEWLINE), "newline") == 0);
  assert(strcmp(token_classname(TOKEN_CLASS_OTHER), "other") == 0);

  token = token_create_pp(TOKEN_PP_IDENTIFIER, "alpha", 5);
  assert(token != NULL);
  assert(token->kind == TOKEN_PP_IDENTIFIER);
  assert(token->length == 5);
  assert(token->spelling != NULL);
  assert(strcmp(token->spelling, "alpha") == 0);
  assert(token->cclass == TOKEN_CLASS_NONE);
  assert(!token->is_keyword);
  assert(!token->leading_space);

  /* A shallow copy does not own the preprocessing spelling. */
  copy = token_construct(token);
  assert(copy != NULL);
  assert(copy->kind == TOKEN_PP_IDENTIFIER);
  assert(copy->spelling == NULL);
  token_destroy(copy);
  token_destroy(token);

  token = token_create_pp(TOKEN_PP_PUNCTUATOR, "+=", 2);
  assert(token != NULL);
  assert(strcmp(token->spelling, "+=") == 0);
  assert(token->length == 2);
  token_destroy(token);

  created = token_create(TOKEN_LCHAR, "name", 7, 4);
  assert(created != NULL);
  assert(created->line == 7);
  assert(created->length == 4);
  assert(token_compare(created, "name") == 0);
  assert(token_compare(created, "nope") != 0);
  token_destroy(created);

  token_destroy(NULL);
  return 0;
}
