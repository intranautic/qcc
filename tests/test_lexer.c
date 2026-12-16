#include <assert.h>
#include <string.h>

#include "qcc/lexer.h"
#include "qcc/preprocess.h"
#include "qcc/source.h"
#include "qcc/token.h"

static size_t scan(Lexer* lexer, const char* text, Token*** out,
  Source** source_out) {
  Source* source = source_create_memory("lex.c", text, strlen(text));
  assert(source != NULL);
  assert(lexer_scan_pp(lexer, source) == 0);
  assert(preprocess_run(lexer) == 0);
  assert(lexer_classify(lexer) == 0);
  *out = lexer->pp_tokens;
  *source_out = source;
  return lexer->pp_count;
}

int main(void) {
  static const char source_text[] =
    "static int value = 0x2a;\n"
    "value += 1;\n";
  static const char* spellings[] = {
    "static", "int", "value", "=", "0x2a", ";",
    "value", "+=", "1", ";"
  };
  static const int classes[] = {
    TOKEN_CLASS_IDENT, TOKEN_CLASS_IDENT, TOKEN_CLASS_IDENT,
    TOKEN_CLASS_PUNCT, TOKEN_CLASS_NUMBER, TOKEN_CLASS_PUNCT,
    TOKEN_CLASS_IDENT, TOKEN_CLASS_PUNCT, TOKEN_CLASS_NUMBER,
    TOKEN_CLASS_PUNCT
  };
  static const int keywords[] = {1, 1, 0, 0, 0, 0, 0, 0, 0, 0};
  static const int lines[] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 2};
  static const int columns[] = {1, 8, 12, 18, 20, 24, 1, 7, 10, 11};
  Lexer* lexer = lexer_create();
  Token** tokens = NULL;
  Source* source = NULL;
  size_t count;
  size_t found = 0;
  int kind = 0;

  assert(lexer != NULL);
  count = scan(lexer, source_text, &tokens, &source);
  assert(count > 0 && tokens != NULL);

  for (size_t i = 0; i < count; i++) {
    Token* token = tokens[i];
    assert(token != NULL);
    if (token->kind == TOKEN_PP_NEWLINE)
      continue;
    assert(found < sizeof(spellings) / sizeof(spellings[0]));
    assert(strcmp(token->spelling, spellings[found]) == 0);
    assert(token->cclass == classes[found]);
    assert(token->is_keyword == keywords[found]);
    assert(token->line == lines[found]);
    assert(token->column == columns[found]);
    found++;
  }
  assert(found == sizeof(spellings) / sizeof(spellings[0]));
  while (lexer_next_pp(lexer) != NULL)
    ;
  assert(lexer_next_pp(lexer) == NULL);
  lexer_destroy(lexer);
  source_destroy(source);

  lexer = lexer_create();
  assert(lexer != NULL);
  count = scan(lexer, "#define N (40 + 2)\nint answer = N;\n", &tokens,
    &source);
  int saw_answer = 0;
  int saw_40 = 0;
  int saw_2 = 0;
  for (size_t i = 0; i < count; i++) {
    Token* token = tokens[i];
    assert(token != NULL);
    if (!token->spelling)
      continue;
    assert(strcmp(token->spelling, "N") != 0);
    if (strcmp(token->spelling, "answer") == 0)
      saw_answer = 1;
    if (strcmp(token->spelling, "40") == 0)
      saw_40 = 1;
    if (strcmp(token->spelling, "2") == 0)
      saw_2 = 1;
  }
  assert(saw_answer && saw_40 && saw_2);
  lexer_destroy(lexer);
  source_destroy(source);

  assert(lexer_pp_single_token("alpha_1", 7, &kind));
  assert(kind == TOKEN_PP_IDENTIFIER);
  assert(lexer_pp_single_token("42", 2, &kind));
  assert(kind == TOKEN_PP_NUMBER);
  assert(lexer_pp_single_token("\"hi\"", 4, &kind));
  assert(kind == TOKEN_PP_STRING);
  assert(lexer_pp_single_token("'a'", 3, &kind));
  assert(kind == TOKEN_PP_CHARACTER);
  assert(lexer_pp_single_token("+=", 2, &kind));
  assert(kind == TOKEN_PP_PUNCTUATOR);
  assert(!lexer_pp_single_token("alpha beta", 10, &kind));
  assert(!lexer_pp_single_token("\"unterminated", 13, &kind));
  assert(!lexer_pp_single_token("", 0, &kind));
  assert(!lexer_pp_single_token(NULL, 0, &kind));
  return 0;
}
