#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/keyword.h"
#include "qcc/lexer.h"
#include "qcc/literal.h"
#include "qcc/logger.h"
#include "qcc/preprocess.h"

#include "qcc/initalloc.h"

static void lexer_pp_reset(Lexer *lexer);

/* --- public lexer api --- */
Lexer *lexer_create(void) {
  Lexer *lexer = malloc(sizeof(Lexer));
  lexer->owned_sources = NULL;
  lexer->keywords = hashmap_create();
  for (size_t i = 0; i < kwrd_count; ++i) {
    hashmap_insert(lexer->keywords,
                   &(Entry){.key = kwrd_names[i], .value = (void *)kwrd_names[i]});
  }
  lexer->pp_tokens = NULL;
  lexer->pp_count = 0;
  lexer->pp_capacity = 0;
  lexer->pp_index = 0;
  lexer->pp_source = NULL;
  lexer->pp_macros = NULL;
  lexer->include_depth = 0;
  lexer->include_paths = NULL;
  lexer->pending = NULL;
  lexer->config = NULL;
  return lexer;
}

void lexer_destroy(Lexer *lexer) {
  Source *tmp = 0;
  if (lexer) {
    lexer_pp_reset(lexer);
    macro_table_destroy(lexer->pp_macros);
    lexer->pp_macros = NULL;
    lexer->pp_source = NULL;
    hashmap_destroy(lexer->keywords);
    while ((tmp = list_fpop(&lexer->owned_sources)) != (void *)-1)
      source_destroy(tmp);
    /* header paths outlive the sources that borrowed them */
    while ((tmp = list_fpop(&lexer->include_paths)) != (void *)-1)
      free(tmp);
    while (lexer->pending) {
      struct include_pending *next = lexer->pending->next;
      for (size_t i = 0; i < lexer->pending->count; ++i)
        token_destroy(lexer->pending->items[i]);
      free(lexer->pending->items);
      free(lexer->pending);
      lexer->pending = next;
    }
    free(lexer);
  }
  return;
}

int lexer_register(Lexer *lexer, Source *source) {
  return (lexer && source) ? list_fpush(&lexer->owned_sources, source) : -1;
}


/* --- preprocessing token scan (C99 5.1.1.2 phases 1-3, 5.2.1.1, 6.4) --- */

/* C99 6.4.6 punctuators, longest spelling first so the first hit is the
   longest match; digraphs included */
static const char *const pp_punctuators[] = {
    "%:%:", "...", "<<=", ">>=", "->", "++", "--", "<<", ">>", "<=", ">=",
    "==",   "!=",  "&&",  "||",  "*=", "/=", "%=", "+=", "-=", "&=", "^=",
    "|=",   "##",  "<:",  ":>",  "<%", "%>", "%:", "[",  "]",  "(",  ")",
    "{",    "}",   ".",   "&",   "*",  "+",  "-",  "~",  "!",  "/",  "%",
    "<",    ">",   "=",   "^",   "|",  "?",  ":",  ";",  ",",  "#",  NULL};

static void lexer_pp_reset(Lexer *lexer) {
  if (!lexer)
    return;
  for (size_t i = 0; i < lexer->pp_count; ++i)
    token_destroy(lexer->pp_tokens[i]);
  free(lexer->pp_tokens);
  lexer->pp_tokens = NULL;
  lexer->pp_count = 0;
  lexer->pp_capacity = 0;
  lexer->pp_index = 0;
  return;
}

static int lexer_pp_push(Lexer *lexer, Token *token) {
  if (lexer->pp_count == lexer->pp_capacity) {
    size_t capacity = lexer->pp_capacity ? lexer->pp_capacity * 2 : 64;
    Token **grown = realloc(lexer->pp_tokens, capacity * sizeof(Token *));
    if (!grown)
      return -1;
    lexer->pp_tokens = grown;
    lexer->pp_capacity = capacity;
  }
  lexer->pp_tokens[lexer->pp_count++] = token;
  return 0;
}

/* length of a universal character name at `i`, 0 when there is none */
static size_t pp_ucn_length(const char *text, size_t i, size_t n) {
  if (i + 1 >= n || text[i] != '\\')
    return 0;
  size_t digits = 0;
  if (text[i + 1] == 'u')
    digits = 4;
  else if (text[i + 1] == 'U')
    digits = 8;
  else
    return 0;
  if (i + 2 + digits > n)
    return 0;
  for (size_t k = 0; k < digits; ++k)
    if (!isxdigit((unsigned char)text[i + 2 + k]))
      return 0;
  return 2 + digits;
}

/* C99 6.4.2.1 identifier-nondigit, universal character names included */
static bool pp_is_ident_nondigit(const char *text, size_t i, size_t n) {
  unsigned char c = (unsigned char)text[i];
  if (isalpha(c) || c == '_' || c >= 0x80)
    return true;
  return pp_ucn_length(text, i, n) != 0;
}

static bool pp_is_digit(char c) { return isdigit((unsigned char)c) != 0; }

/* C99 6.4.8 pp-number, unvalidated: the whole spelling is one token */
static size_t pp_scan_number(const char *text, size_t i, size_t n) {
  size_t j = i + 1;
  for (;;) {
    if (j + 1 < n &&
        (text[j] == 'e' || text[j] == 'E' || text[j] == 'p' ||
         text[j] == 'P') &&
        (text[j + 1] == '+' || text[j + 1] == '-')) {
      j += 2;
      continue;
    }
    if (j < n && (pp_is_digit(text[j]) || text[j] == '.' ||
                  pp_is_ident_nondigit(text, j, n))) {
      size_t ucn = pp_ucn_length(text, j, n);
      j += ucn ? ucn : 1;
      continue;
    }
    break;
  }
  return j;
}

/*
 * Scan a character constant or string literal whose opening quote sits at
 * `i`.  Returns the offset just past the closing quote, 0 when the literal is
 * not terminated on its logical line.
 */
static size_t pp_scan_quoted(const char *text, size_t i, size_t n, char quote) {
  for (size_t j = i + 1; j < n; ++j) {
    if (text[j] == '\\' && j + 1 < n) {
      j += 1; /* an escape never terminates the literal */
      continue;
    }
    if (text[j] == quote)
      return j + 1;
    if (text[j] == '\n')
      return 0;
  }
  return 0;
}

static size_t pp_punctuator_length(const char *text, size_t i, size_t n) {
  for (int k = 0; pp_punctuators[k]; ++k) {
    size_t len = strlen(pp_punctuators[k]);
    if (i + len <= n && !strncmp(text + i, pp_punctuators[k], len))
      return len;
  }
  return 0;
}

bool lexer_pp_single_token(const char *text, size_t n, int *kind) {
  if (!text || n == 0)
    return false;

  char c = text[0];
  size_t end = 0;
  int found = TOKEN_PP_OTHER;

  if ((c == 'L' && n > 1 && (text[1] == '"' || text[1] == '\'')) || c == '"' ||
      c == '\'') {
    size_t quote_at = (c == 'L') ? 1 : 0;
    end = pp_scan_quoted(text, quote_at, n, text[quote_at]);
    if (end != n)
      return false;
    found = (text[quote_at] == '"') ? TOKEN_PP_STRING : TOKEN_PP_CHARACTER;
  } else if (pp_is_ident_nondigit(text, 0, n)) {
    while (end < n) {
      size_t ucn = pp_ucn_length(text, end, n);
      if (ucn) {
        end += ucn;
        continue;
      }
      if (!pp_is_digit(text[end]) && !pp_is_ident_nondigit(text, end, n))
        break;
      end += 1;
    }
    if (end != n)
      return false;
    found = TOKEN_PP_IDENTIFIER;
  } else if (pp_is_digit(c) || (c == '.' && n > 1 && pp_is_digit(text[1]))) {
    end = pp_scan_number(text, 0, n);
    if (end != n)
      return false;
    found = TOKEN_PP_NUMBER;
  } else {
    size_t len = pp_punctuator_length(text, 0, n);
    if (len == n)
      found = TOKEN_PP_PUNCTUATOR;
    else if (n > 1)
      return false;
  }

  if (kind)
    *kind = found;
  return true;
}

static int lexer_pp_fail(Source *source, size_t logical, const char *message) {
  int line = 1;
  int column = 1;
  source_position(source, source_phys_start(source, logical), &line, &column);
  return source_error(source, line, column, "%s", message);
}

int lexer_scan_pp(Lexer *lexer, Source *source) {
  if (!lexer || !source)
    return -1;

  lexer_pp_reset(lexer);
  lexer->pp_source = source;

  if (!source->contents)
    source_fill(source);
  if (!source->contents)
    return source_error(source, 1, 1, "cannot read source file");

  if (source_translate(source) != 0)
    return source_error(source, 1, 1, "out of memory while translating source");

  const char *text = source->logical;
  size_t n = source->logical_size;
  bool space = false;
  bool line_start = true;

  for (size_t i = 0; i < n;) {
    char c = text[i];

    if (c == '\n') {
      Token *tok = token_create_pp(TOKEN_PP_NEWLINE, text + i, 1);
      if (!tok)
        return source_error(source, 1, 1, "out of memory while scanning");
      tok->phys_start = source_phys_start(source, i);
      tok->phys_end = source_phys_end(source, i);
      source_position(source, tok->phys_start, &tok->line, &tok->column);
      source_position(source, tok->phys_end, &tok->end_line, &tok->end_column);
      tok->leading_space = space;
      tok->line_start = line_start;
      tok->origin = source;
      if (lexer_pp_push(lexer, tok) != 0) {
        token_destroy(tok);
        return source_error(source, 1, 1, "out of memory while scanning");
      }
      space = false;
      line_start = true;
      i += 1;
      continue;
    }

    if (c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r') {
      space = true;
      i += 1;
      continue;
    }

    /* phase 3: a comment becomes white space, so it separates tokens */
    if (c == '/' && i + 1 < n && text[i + 1] == '*') {
      size_t j = i + 2;
      bool closed = false;
      while (j + 1 < n) {
        if (text[j] == '*' && text[j + 1] == '/') {
          j += 2;
          closed = true;
          break;
        }
        j += 1;
      }
      if (!closed) {
        int status = lexer_pp_fail(source, i, "unterminated comment");
        lexer_pp_reset(lexer);
        return status;
      }
      space = true;
      i = j;
      continue;
    }

    if (c == '/' && i + 1 < n && text[i + 1] == '/') {
      size_t j = i + 2;
      while (j < n && text[j] != '\n')
        j += 1;
      space = true;
      i = j;
      continue;
    }

    size_t start = i;
    size_t end = i;
    int kind = TOKEN_PP_OTHER;

    if ((c == 'L' && i + 1 < n &&
         (text[i + 1] == '"' || text[i + 1] == '\'')) ||
        c == '"' || c == '\'') {
      size_t quote_at = (c == 'L') ? i + 1 : i;
      char quote = text[quote_at];
      size_t closed = pp_scan_quoted(text, quote_at, n, quote);
      if (!closed) {
        int status =
            lexer_pp_fail(source, start,
                          quote == '"' ? "unterminated string literal"
                                       : "unterminated character constant");
        lexer_pp_reset(lexer);
        return status;
      }
      end = closed;
      kind = (quote == '"') ? TOKEN_PP_STRING : TOKEN_PP_CHARACTER;
    } else if (pp_is_ident_nondigit(text, i, n)) {
      end = i;
      while (end < n) {
        size_t ucn = pp_ucn_length(text, end, n);
        if (ucn) {
          end += ucn;
          continue;
        }
        if (!pp_is_digit(text[end]) && !pp_is_ident_nondigit(text, end, n))
          break;
        end += 1;
      }
      kind = TOKEN_PP_IDENTIFIER;
    } else if (pp_is_digit(c) ||
               (c == '.' && i + 1 < n && pp_is_digit(text[i + 1]))) {
      end = pp_scan_number(text, i, n);
      kind = TOKEN_PP_NUMBER;
    } else {
      size_t len = pp_punctuator_length(text, i, n);
      end = i + (len ? len : 1);
      kind = len ? TOKEN_PP_PUNCTUATOR : TOKEN_PP_OTHER;
    }

    Token *tok = token_create_pp(kind, text + start, end - start);
    if (!tok)
      return source_error(source, 1, 1, "out of memory while scanning");
    tok->phys_start = source_phys_start(source, start);
    tok->phys_end = source_phys_end(source, end - 1);
    source_position(source, tok->phys_start, &tok->line, &tok->column);
    source_position(source, tok->phys_end, &tok->end_line, &tok->end_column);
    tok->leading_space = space;
    tok->line_start = line_start;
    tok->origin = source;
    if (lexer_pp_push(lexer, tok) != 0) {
      token_destroy(tok);
      return source_error(source, 1, 1, "out of memory while scanning");
    }

    space = false;
    line_start = false;
    i = end;
  }

  return 0;
}

const Token *lexer_next_pp(Lexer *lexer) {
  if (!lexer || lexer->pp_index >= lexer->pp_count)
    return NULL;
  return lexer->pp_tokens[lexer->pp_index++];
}

void lexer_pp_take(Lexer *lexer, Token **tokens, size_t count) {
  if (!lexer)
    return;

  for (size_t i = 0; i < lexer->pp_count; ++i)
    token_destroy(lexer->pp_tokens[i]);
  free(lexer->pp_tokens);

  lexer->pp_tokens = tokens;
  lexer->pp_count = count;
  lexer->pp_capacity = count;
  lexer->pp_index = 0;
  return;
}

/*
 * Splice the preprocessed header streams recorded by include_process into
 * the installed scan, at the newline their #include line marked.  Lives in
 * include.c; the prototype stays local because no header of this task's
 * file list owns it.
 */
extern int include_splice(Lexer *lexer);

int lexer_classify(Lexer *lexer) {
  if (!lexer)
    return -1;

  int spliced = include_splice(lexer);
  if (spliced != 0)
    return spliced;

  for (size_t i = 0; i < lexer->pp_count; ++i) {
    Token *tok = lexer->pp_tokens[i];
    if (!tok)
      return -1;

    switch (tok->kind) {
    case TOKEN_PP_IDENTIFIER:
      tok->cclass = TOKEN_CLASS_IDENT;
      break;
    case TOKEN_PP_NUMBER:
      tok->cclass = TOKEN_CLASS_NUMBER;
      break;
    case TOKEN_PP_CHARACTER:
      tok->cclass = TOKEN_CLASS_CHAR;
      break;
    case TOKEN_PP_STRING:
      tok->cclass = TOKEN_CLASS_STRING;
      break;
    case TOKEN_PP_PUNCTUATOR:
      tok->cclass = TOKEN_CLASS_PUNCT;
      break;
    case TOKEN_PP_NEWLINE:
      tok->cclass = TOKEN_CLASS_NEWLINE;
      break;
    default:
      tok->cclass = TOKEN_CLASS_OTHER;
      break;
    }

    /*
     * Keyword recognition is recorded but does not change the class name:
     * an identifier that happens to be a C99 keyword still classifies as an
     * identifier token, which is what the preprocessing probe reports.
     */
    tok->is_keyword = false;
    if (tok->cclass == TOKEN_CLASS_IDENT && lexer->keywords && tok->spelling) {
      Entry *entry = hashmap_retrieve(lexer->keywords, tok->spelling);
      /* hashmap_nretrieve compares a prefix, so the length is checked here */
      if (entry && entry->key && strlen(entry->key) == strlen(tok->spelling))
        tok->is_keyword = true;
    }
  }

  /*
   * Literal conversion runs after per-token classification (C99 5.1.1.2
   * phase 7): adjacent string literals concatenate into the first token,
   * and consumed tokens leave NULL holes that form the array tail.
   */
  int converted =
      literal_convert(lexer->pp_tokens, lexer->pp_count, lexer->pp_source);
  if (converted != 0)
    return converted;
  while (lexer->pp_count > 0 && !lexer->pp_tokens[lexer->pp_count - 1])
    --lexer->pp_count;

  return 0;
}
