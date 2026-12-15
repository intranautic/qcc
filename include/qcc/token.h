#ifndef TOKEN_H_
#define TOKEN_H_

#include <stdbool.h>
#include <stddef.h>

#include "qcc/keyword.h"
#include "qcc/source.h"


/*
 * C token classes assigned by lexer_classify (C99 6.4).  The probe names of
 * these classes are the stable lowercase names used by tests/pp_dump.c.
 */
typedef enum {
  TOKEN_CLASS_NONE = 0,
  TOKEN_CLASS_IDENT,
  TOKEN_CLASS_NUMBER,
  TOKEN_CLASS_CHAR,
  TOKEN_CLASS_STRING,
  TOKEN_CLASS_PUNCT,
  TOKEN_CLASS_NEWLINE,
  TOKEN_CLASS_OTHER
} TokenClass;

typedef struct token Token;
struct token {
  enum {
    TOKEN_IDENTIFIER = 1,
    TOKEN_KEYWORD,

    // literals
    TOKEN_LCHAR,
    TOKEN_LSTRING,
    TOKEN_LINTEGER,
    TOKEN_LFLOAT,

    // binary operators
    TOKEN_ADD,
    TOKEN_SUB,
    TOKEN_MUL,
    TOKEN_DIV,
    TOKEN_MOD,

    // comparison
    TOKEN_EQ,
    TOKEN_NE,
    TOKEN_GT,
    TOKEN_LT,
    TOKEN_GTE,
    TOKEN_LTE,

    // logical
    TOKEN_LAND,
    TOKEN_LOR,
    TOKEN_LNOT,

    // bitwise
    TOKEN_BNOT,
    TOKEN_BAND,
    TOKEN_BOR,
    TOKEN_BXOR,
    TOKEN_BLSHIFT,
    TOKEN_BRSHIFT,

    // assignment
    TOKEN_ASSIGN,
    TOKEN_ASGN_ADD,
    TOKEN_ASGN_SUB,
    TOKEN_ASGN_MUL,
    TOKEN_ASGN_DIV,
    TOKEN_ASGN_MOD,
    TOKEN_ASGN_BAND,
    TOKEN_ASGN_BOR,
    TOKEN_ASGN_BXOR,
    TOKEN_ASGN_BLSHIFT,
    TOKEN_ASGN_BRSHIFT,

    // punctuators
    TOKEN_SEMICOLON,
    TOKEN_COLON,
    TOKEN_COMMA,
    // ()
    TOKEN_LPAREN,
    TOKEN_RPAREN,
    // []
    TOKEN_LBRACKET,
    TOKEN_RBRACKET,
    // {}
    TOKEN_LBRACE,
    TOKEN_RBRACE,

    // member
    TOKEN_DOT,
    TOKEN_ARROW,

    // unary operators
    TOKEN_INC,
    TOKEN_DEC,

    // ternary
    TOKEN_QUESTION,

    // ellipsis
    TOKEN_ELLIPSIS,

    // preprocessor
    TOKEN_DIRECTIVE,
    TOKEN_MACRO,
    TOKEN_BACKSLASH,
    TOKEN_PPNUMBER,
    TOKEN_PPCHAR,
    TOKEN_PPSTRING,

    TOKEN_EOF,

    /* preprocessing token kinds produced by lexer_scan_pp (C99 6.4) */
    TOKEN_PP_IDENTIFIER,
    TOKEN_PP_NUMBER,
    TOKEN_PP_CHARACTER,
    TOKEN_PP_STRING,
    TOKEN_PP_PUNCTUATOR,
    TOKEN_PP_NEWLINE,
    TOKEN_PP_OTHER,

    TOKEN_NONE = 0
  } kind;
  int length;
  char* loc;
  int line;
  union {
    char c;
    char* s;
    long i;
    double f;
    char* ident;
    Keyword* keyword;
  } value;

  /* --- preprocessing token location, only set by lexer_scan_pp --- */
  char* spelling;      /* owned NUL terminated copy of the token spelling */
  size_t phys_start;   /* offset in Source.contents of the first character */
  size_t phys_end;     /* offset in Source.contents just past the last one */
  int column;          /* 1-based physical column of the first character */
  int end_line;        /* physical line of phys_end */
  int end_column;      /* physical column of phys_end */
  bool leading_space;  /* white space or a comment preceded this token */
  bool line_start;     /* first preprocessing token of its logical line */
  Source* origin;      /* borrowed source this token was scanned from */

  /* --- C token classification, only set by lexer_classify --- */
  int cclass;          /* TokenClass of this preprocessing token */
  bool is_keyword;     /* identifier spelling is a C99 keyword */
};

/* token constructor/destructor methods */
Token* token_create(int kind, char* loc, int line, int length);
Token* token_construct(Token* token);
void token_destroy(Token* token);

/* preprocessing token constructor, owns a copy of `spelling` */
Token* token_create_pp(int kind, const char* spelling, size_t length);

/* debugging routines for token */
int token_compare(Token* token, const char* string);
void token_printlit(Token* token);
const char* token_tostring(int kind);
/* lowercase, stable probe name of a preprocessing token kind */
const char* token_ppname(int kind);
/* lowercase, stable probe name of a C token class (TokenClass) */
const char* token_classname(int cclass);
void token_dump(Token* token);
#endif // TOKEN_H_
