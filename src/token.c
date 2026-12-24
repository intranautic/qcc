#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/token.h"

Token *token_create(int kind, char *loc, int line, int length) {
  Token *token = malloc(sizeof(Token));
  token->kind = kind;
  token->loc = loc;
  token->line = line;
  token->length = length;
  // init to null
  token->value.i = 0;
  token->spelling = NULL;
  token->phys_start = 0;
  token->phys_end = 0;
  token->column = 0;
  token->end_line = 0;
  token->end_column = 0;
  token->leading_space = false;
  token->line_start = false;
  token->origin = NULL;
  token->cclass = TOKEN_CLASS_NONE;
  token->is_keyword = false;
  return token;
}

Token *token_construct(Token *token2) {
  Token *token = malloc(sizeof(Token));
  // shallow copy
  *token = *token2;
  // a shallow copy never owns a spelling, only lexer_scan_pp allocates one
  token->spelling = NULL;
  return token;
}

Token *token_create_pp(int kind, const char *spelling, size_t length) {
  Token *token = token_create(kind, NULL, 0, (int)length);
  if (!token)
    return NULL;
  token->spelling = malloc(length + 1);
  if (!token->spelling) {
    free(token);
    return NULL;
  }
  memcpy(token->spelling, spelling, length);
  token->spelling[length] = '\0';
  return token;
}

void token_destroy(Token *token) {
  if (token) {
    switch (token->kind) {
    case TOKEN_IDENTIFIER:
      free(token->value.ident);
      break;
    default:
      break;
    }
    free(token->spelling);
    free(token);
  }
  return;
}

int token_compare(Token *token, const char *string) {
  return strncmp(token->loc, string, token->length);
}

void token_printlit(Token *token) {
  switch (token->kind) {
  case TOKEN_LCHAR:
    putchar(token->value.c);
    putchar(10);
    break;
  case TOKEN_LSTRING:
    puts(token->value.s);
    break;
  case TOKEN_LINTEGER:
    printf("%ld\n", token->value.i);
    break;
  case TOKEN_LFLOAT:
    printf("%lf\n", token->value.f);
  default:
    break;
  }
  return;
}

const char *token_tostring(int kind) {
  static const char *tok_map[] = {[TOKEN_IDENTIFIER] = "TOKEN_IDENTIFIER",
                                  [TOKEN_KEYWORD] = "TOKEN_KEYWORD",
                                  [TOKEN_LCHAR] = "TOKEN_LCHAR",
                                  [TOKEN_LSTRING] = "TOKEN_LSTRING",
                                  [TOKEN_LINTEGER] = "TOKEN_LINTEGER",
                                  [TOKEN_LFLOAT] = "TOKEN_LFLOAT",
                                  [TOKEN_ADD] = "TOKEN_ADD",
                                  [TOKEN_SUB] = "TOKEN_SUB",
                                  [TOKEN_MUL] = "TOKEN_MUL",
                                  [TOKEN_DIV] = "TOKEN_DIV",
                                  [TOKEN_MOD] = "TOKEN_MOD",
                                  [TOKEN_EQ] = "TOKEN_EQ",
                                  [TOKEN_NE] = "TOKEN_NE",
                                  [TOKEN_GT] = "TOKEN_GT",
                                  [TOKEN_LT] = "TOKEN_LT",
                                  [TOKEN_GTE] = "TOKEN_GTE",
                                  [TOKEN_LTE] = "TOKEN_LTE",
                                  [TOKEN_LAND] = "TOKEN_LAND",
                                  [TOKEN_LOR] = "TOKEN_LNOR",
                                  [TOKEN_LNOT] = "TOKEN_LNOT",
                                  [TOKEN_BNOT] = "TOKEN_BNOT",
                                  [TOKEN_BAND] = "TOKEN_BAND",
                                  [TOKEN_BOR] = "TOKEN_BOR",
                                  [TOKEN_BXOR] = "TOKEN_BXOR",
                                  [TOKEN_BLSHIFT] = "TOKEN_BLSHIFT",
                                  [TOKEN_BRSHIFT] = "TOKEN_BRSHIFT",
                                  [TOKEN_ASSIGN] = "TOKEN_ASSIGN",
                                  [TOKEN_ASGN_ADD] = "TOKEN_ASGN_ADD",
                                  [TOKEN_ASGN_SUB] = "TOKEN_ASGN_SUB",
                                  [TOKEN_ASGN_MUL] = "TOKEN_ASGN_MUL",
                                  [TOKEN_ASGN_DIV] = "TOKEN_ASGN_DIV",
                                  [TOKEN_ASGN_MOD] = "TOKEN_ASGN_MOD",
                                  [TOKEN_ASGN_BAND] = "TOKEN_ASGN_BAND",
                                  [TOKEN_ASGN_BOR] = "TOKEN_ASGN_BOR",
                                  [TOKEN_ASGN_BXOR] = "TOKEN_ASGN_BXOR",
                                  [TOKEN_ASGN_BLSHIFT] = "TOKEN_ASGN_BLSHIFT",
                                  [TOKEN_ASGN_BRSHIFT] = "TOKEN_ASGN_BRSHIFT",
                                  [TOKEN_SEMICOLON] = "TOKEN_SEMICOLON",
                                  [TOKEN_COLON] = "TOKEN_COLON",
                                  [TOKEN_COMMA] = "TOKEN_COMMA",
                                  [TOKEN_LPAREN] = "TOKEN_LPAREN",
                                  [TOKEN_RPAREN] = "TOKEN_RPAREN",
                                  [TOKEN_LBRACKET] = "TOKEN_LBRACKET",
                                  [TOKEN_RBRACKET] = "TOKEN_RBRACKET",
                                  [TOKEN_LBRACE] = "TOKEN_LBRACE",
                                  [TOKEN_RBRACE] = "TOKEN_RBRACE",
                                  [TOKEN_DOT] = "TOKEN_DOT",
                                  [TOKEN_ARROW] = "TOKEN_ARROW",
                                  [TOKEN_INC] = "TOKEN_INC",
                                  [TOKEN_DEC] = "TOKEN_DEC",
                                  [TOKEN_QUESTION] = "TOKEN_QUESTION",
                                  [TOKEN_ELLIPSIS] = "TOKEN_ELLIPSIS",
                                  [TOKEN_DIRECTIVE] = "TOKEN_DIRECTIVE",
                                  [TOKEN_MACRO] = "TOKEN_MACRO",
                                  [TOKEN_BACKSLASH] = "TOKEN_BACKSLASH",
                                  [TOKEN_PPNUMBER] = "TOKEN_PPNUMBER",
                                  [TOKEN_PPCHAR] = "TOKEN_PPCHAR",
                                  [TOKEN_PPSTRING] = "TOKEN_PPSTRING",
                                  [TOKEN_EOF] = "TOKEN_EOF",
                                  [TOKEN_NONE] = "TOKEN_NONE",
                                  [TOKEN_PP_IDENTIFIER] = "TOKEN_PP_IDENTIFIER",
                                  [TOKEN_PP_NUMBER] = "TOKEN_PP_NUMBER",
                                  [TOKEN_PP_CHARACTER] = "TOKEN_PP_CHARACTER",
                                  [TOKEN_PP_STRING] = "TOKEN_PP_STRING",
                                  [TOKEN_PP_PUNCTUATOR] = "TOKEN_PP_PUNCTUATOR",
                                  [TOKEN_PP_NEWLINE] = "TOKEN_PP_NEWLINE",
                                  [TOKEN_PP_OTHER] = "TOKEN_PP_OTHER"};
  return tok_map[kind];
}

const char *token_ppname(int kind) {
  switch (kind) {
  case TOKEN_PP_IDENTIFIER:
    return "ident";
  case TOKEN_PP_NUMBER:
    return "number";
  case TOKEN_PP_CHARACTER:
    return "char";
  case TOKEN_PP_STRING:
    return "string";
  case TOKEN_PP_PUNCTUATOR:
    return "punct";
  case TOKEN_PP_NEWLINE:
    return "newline";
  case TOKEN_PP_OTHER:
    return "other";
  default:
    return token_tostring(kind);
  }
}

const char *token_classname(int cclass) {
  switch (cclass) {
  case TOKEN_CLASS_IDENT:
    return "ident";
  case TOKEN_CLASS_NUMBER:
    return "number";
  case TOKEN_CLASS_CHAR:
    return "char";
  case TOKEN_CLASS_STRING:
    return "string";
  case TOKEN_CLASS_PUNCT:
    return "punct";
  case TOKEN_CLASS_NEWLINE:
    return "newline";
  case TOKEN_CLASS_OTHER:
    return "other";
  default:
    return "none";
  }
}

void token_dump(Token *token) {
  printf("Token {\n\tkind: %s\n\tlength: %d\n\tlocation: %p\n\tline: "
         "%d\n\tvalue: ",
         token_tostring(token->kind), token->length, token->loc, token->line);
  switch (token->kind) {
  case TOKEN_IDENTIFIER:
    printf("%s\n", token->value.ident);
  case TOKEN_KEYWORD:
    printf("%s\n", token->value.keyword->str);
  case TOKEN_LCHAR:
    printf("%c\n", token->value.c);
    break;
  case TOKEN_LSTRING:
    printf("%s\n", token->value.s);
    break;
  case TOKEN_LINTEGER:
    printf("%ld\n", token->value.i);
    break;
  case TOKEN_LFLOAT:
    printf("%lf\n", token->value.f);
    break;
  default:
    puts("NONE");
    break;
  };
  puts("}");
  return;
}
