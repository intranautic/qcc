#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "qcc/lexer.h"
#include "qcc/logger.h"
#include "qcc/keyword.h"
#include "qcc/unicode.h"
#include "qcc/preprocess.h"

#include "qcc/initalloc.h"

#define NEXT(ptr) (*((ptr) + 1))
#define PREV(ptr) (*((ptr) - 1))
#define IS_NUMCONST(ptr) \
  (isdigit(*ptr) || (*ptr == '.' && isdigit(NEXT(ptr))))
#define IS_IDENT0(c) (isalpha(c) || c == '_')
#define IS_IDENT1(c) (isalpha(c) || c == '_' || isdigit(c))
#define IS_E(c) (c == 'e' || c == 'E')
#define SUFFIX_U(c) (c == 'u' || c == 'U')
#define SUFFIX_F(c) (c == 'f' || c == 'F')
#define SUFFIX_L(c) (c == 'l' || c == 'L')
#define SUFFIX_LL(ptr) (SUFFIX_L(*ptr) && SUFFIX_L(NEXT(ptr)))

static void lexer_pp_reset(Lexer* lexer);

static int handle_ignore(Source* source) {
  while (*source->cursor) {
    int skip=0;
    switch (*source->cursor) {
      case '\r':
      case '\n':
        source->line++;
      case '\t':
      case ' ':
        source->cursor++;
        skip++;
        break;
      default:
        return skip;
    }
  }
  return 0;
}

static int lexer_comment(Source* source) {
  int delta = 1;
  switch (*source->cursor) {
    case '/':
      while (*source->cursor != '\n')
        source->cursor++;
      source->cursor++;
      return delta;
    case '*':
      source->cursor++;
      while (*source->cursor) {
        if (*source->cursor == '\n')
          delta++;
        else if (*source->cursor == '*') {
          if (NEXT(source->cursor) == '/') {
            source->cursor += 2;
            break;
          }
        }
        source->cursor++;
        if (!*source->cursor) {
          logger_fatal(-1, "Unterminated multi-line comment %s:%d\n",
            source->path, source->line);
        }
      }
      return delta;
  }
  return -1;
}

static int lexer_skip(Source* source) {
  int delta = 0;
  handle_ignore(source);
  while (*source->cursor == '/') {
    if (NEXT(source->cursor) != '*' || NEXT(source->cursor) != '/')
      break;
    source->cursor++;
    delta = lexer_comment(source);
    if (delta == -1) {
      logger_fatal(-1, "Could not tokenize comment %s:%d\n",
        source->path, source->line);
    }
    source->line += delta;
    handle_ignore(source);
  }
  return delta;
}

static Token* lexer_opsep(Source* source) {
  Token tok;
  switch (*source->cursor) {
    case '+':
      switch (NEXT(source->cursor)) {
        case '+':
          tok = (Token){TOKEN_INC, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_ASGN_ADD, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_ADD, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '-':
      switch (NEXT(source->cursor)) {
        case '-':
          tok = (Token){TOKEN_DEC, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_ASGN_SUB, 2, source->cursor, source->line, 0};
          break;
        case '>':
          tok = (Token){TOKEN_ARROW, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_SUB, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '&':
      switch (NEXT(source->cursor)) {
        case '&':
          tok = (Token){TOKEN_LAND, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_ASGN_BAND, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_BAND, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '|':
      switch (NEXT(source->cursor)) {
        case '|':
          tok = (Token){TOKEN_LOR, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_ASGN_BOR, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_BOR, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '>':
      switch (NEXT(source->cursor)) {
        case '>':
          tok = (NEXT(source->cursor + 1) == '=')
            ? (Token){TOKEN_ASGN_BRSHIFT, 3, source->cursor, source->line, 0}
            : (Token){TOKEN_BRSHIFT, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_GTE, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_GT, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '<':
      switch (NEXT(source->cursor)) {
        case '<':
          tok = (NEXT(source->cursor + 1) == '=')
            ? (Token){TOKEN_ASGN_BLSHIFT, 3, source->cursor, source->line, 0}
            : (Token){TOKEN_BLSHIFT, 2, source->cursor, source->line, 0};
          break;
        case '=':
          tok = (Token){TOKEN_LTE, 2, source->cursor, source->line, 0};
          break;
        default:
          tok = (Token){TOKEN_LT, 1, source->cursor, source->line, 0};
          break;
      }
      break;
    case '*':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_ASGN_MUL, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_MUL, 1, source->cursor, source->line, 0};
      break;
    case '/':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_ASGN_DIV, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_DIV, 1, source->cursor, source->line, 0};
      break;
    case '%':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_ASGN_MOD, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_MOD, 1, source->cursor, source->line, 0};
      break;
    case '!':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_NE, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_BNOT, 1, source->cursor, source->line, 0};
      break;
    case '^':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_ASGN_BXOR, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_BXOR, 1, source->cursor, source->line, 0};
      break;
    case '=':
      tok = (NEXT(source->cursor) == '=')
        ? (Token){TOKEN_EQ, 2, source->cursor, source->line, 0}
        : (Token){TOKEN_ASSIGN, 1, source->cursor, source->line, 0};
      break;
    case '~':
      tok = (Token){TOKEN_BNOT, 1, source->cursor, source->line, 0};
      break;
    case ';':
      tok = (Token){TOKEN_SEMICOLON, 1, source->cursor, source->line, 0};
      break;
    case ':':
      tok = (Token){TOKEN_COLON, 1, source->cursor, source->line, 0};
      break;
    case ',':
      tok = (Token){TOKEN_COMMA, 1, source->cursor, source->line, 0};
      break;
    case '(':
      tok = (Token){TOKEN_LPAREN, 1, source->cursor, source->line, 0};
      break;
    case ')':
      tok = (Token){TOKEN_RPAREN, 1, source->cursor, source->line, 0};
      break;
    case '[':
      tok = (Token){TOKEN_LBRACKET, 1, source->cursor, source->line, 0};
      break;
    case ']':
      tok = (Token){TOKEN_RBRACKET, 1, source->cursor, source->line, 0};
      break;
    case '{': 
      tok = (Token){TOKEN_LBRACE, 1, source->cursor, source->line, 0};
      break;
    case '}':
      tok = (Token){TOKEN_RBRACE, 1, source->cursor, source->line, 0};
      break;
    case '.':
      tok = (Token){TOKEN_DOT, 1, source->cursor, source->line, 0};
      break;
    case '?':
      tok = (Token){TOKEN_QUESTION, 1, source->cursor, source->line, 0};
      break;
    default: return 0;
  }
  source->cursor += tok.length;
  return token_create(tok.kind, tok.loc, tok.line, tok.length);
}

static Token* lexer_identifier(Source* source) {
  char* origin = source->cursor;
  for (origin = source->cursor; IS_IDENT1(*source->cursor); source->cursor++);

  return INIT_ALLOC(Token, {
    .kind = TOKEN_IDENTIFIER,
    .length = source->cursor-origin,
    .loc = origin,
    .line = source->line,
    .value.ident = strndup(origin, source->cursor-origin)
  });
}

static Token* lexer_charconst(Source* source, encoding_t encoding) {
  char* origin = source->cursor;
  source->cursor++; // skip opening quote
  
  Token* tok = INIT_ALLOC(Token, {
    .kind = TOKEN_LCHAR,
    .loc = origin,
    .line = source->line,
    .value.i = 0
  });

  if (*source->cursor == '\'') {
    logger_fatal(-1, "Empty character constant %s:%d\n", 
      source->path, source->line);
  }

  if (*source->cursor == '\\') {
    source->cursor++;
    switch (*source->cursor) {
      case 'n': tok->value.i = '\n'; break;
      case 't': tok->value.i = '\t'; break;
      case 'v': tok->value.i = '\v'; break;
      case 'b': tok->value.i = '\b'; break;
      case 'r': tok->value.i = '\r'; break;
      case 'f': tok->value.i = '\f'; break;
      case 'a': tok->value.i = '\a'; break;
      case '\\': tok->value.i = '\\'; break;
      case '?': tok->value.i = '\?'; break;
      case '\'': tok->value.i = '\''; break;
      case '\"': tok->value.i = '\"'; break;
      case '0': tok->value.i = '\0'; break;
      default:
        logger_fatal(-1, "Invalid escape sequence %s:%d\n",
          source->path, source->line);
    }
    source->cursor++;
  } else {
    tok->value.i = *source->cursor++;
  }

  if (*source->cursor != '\'') {
    logger_fatal(-1, "Unterminated character constant %s:%d\n",
      source->path, source->line);
  }
  
  source->cursor++; // skip closing quote
  tok->length = source->cursor - origin;
  return tok;
}

static Token* lexer_strconst(Source* source, encoding_t encoding) {
  char* origin = source->cursor;
  source->cursor++; // skip opening quote
  
  char buffer[4096];
  int len = 0;

  while (*source->cursor && *source->cursor != '\"') {
    if (*source->cursor == '\\') {
      source->cursor++;
      switch (*source->cursor) {
        case 'n': buffer[len++] = '\n'; break;
        case 't': buffer[len++] = '\t'; break;
        case 'v': buffer[len++] = '\v'; break;
        case 'b': buffer[len++] = '\b'; break;
        case 'r': buffer[len++] = '\r'; break;
        case 'f': buffer[len++] = '\f'; break;
        case 'a': buffer[len++] = '\a'; break;
        case '\\': buffer[len++] = '\\'; break;
        case '?': buffer[len++] = '\?'; break;
        case '\'': buffer[len++] = '\''; break;
        case '\"': buffer[len++] = '\"'; break;
        case '0': buffer[len++] = '\0'; break;
        default:
          logger_fatal(-1, "Invalid escape sequence %s:%d\n",
            source->path, source->line);
      }
      source->cursor++;
    } else if (*source->cursor == '\n') {
      logger_fatal(-1, "Newline in string constant %s:%d\n",
        source->path, source->line);
    } else {
      buffer[len++] = *source->cursor++;
    }
  }

  if (*source->cursor != '\"') {
    logger_fatal(-1, "Unterminated string constant %s:%d\n",
      source->path, source->line);
  }

  buffer[len] = '\0';
  source->cursor++; // skip closing quote

  Token* tok = INIT_ALLOC(Token, {
    .kind = TOKEN_LSTRING,
    .loc = origin,
    .line = source->line,
    .length = source->cursor - origin,
    .value.s = strdup(buffer)
  });

  return tok;
}

static int lexer_isfloat(char* cursor, int base) {
  char* end = cursor;
  if (*cursor) {
    if (*cursor == '.')
      return true;

    if (strtol(cursor, &end, base)) {
      switch (*end) {
        case '.':
        case 'p':
        case 'P':
          return true;
        default: break;
      }
    }
  }
  return false;
}

static Token* lexer_floatconst(Source* source) {
  Token tok = {
    .kind = TOKEN_LFLOAT,
    .length = 0,
    .loc = source->cursor,
    .value.f = 0
  };

  if (!(tok.value.f = strtod(tok.loc, &source->cursor)))
    return 0;

  tok.length = source->cursor - tok.loc;
  // handle suffix
  switch (*source->cursor) {
    case 'l':
    case 'L':
    case 'f':
    case 'F':
      source->cursor++;
    default: break;
  }
  return token_construct(&tok);
}

static Token* lexer_numconst(Source* source) {
  int base = 10;
  if (*source->cursor == '0') {
    if (NEXT(source->cursor) == 'x' || NEXT(source->cursor) == 'X')
      base = 16;
    else if (isdigit(NEXT(source->cursor)))
      base = 8;
  }

  if (lexer_isfloat(source->cursor, base))
    return lexer_floatconst(source);

  char* origin = source->cursor;
  Token* tok = INIT_ALLOC(Token, {
    .kind = TOKEN_LINTEGER,
    .loc = source->cursor,
    .line = source->line,
    .value.i = strtol(origin, &source->cursor, base)
  });

  tok->length = source->cursor - origin;
  return tok;
}

static Token* lexer_internal(Lexer* lexer) {
  Source* source = (Source *)list_top(lexer->sources);
  if (*source->cursor) {
    lexer_skip(source);

    // handle preprocessor directive here
    while (*source->cursor == '#') {
      preprocess_directive(lexer);
      source = (Source *)list_top(lexer->sources);
      lexer_skip(source);
    }
    // TODO: tokenize str/char const & wide unicode

    // tokenize numeric constants
    if (IS_NUMCONST(source->cursor))
      return lexer_numconst(source);

    // tokenize identifiers or keywords
    if (IS_IDENT0(*source->cursor)) {
      Token* tok = lexer_identifier(source);
      if (!tok) { 
        logger_fatal(-1, "Could not tokenize identifier %s:%d\n",
          source->path, source->line);
      }

      // if identifier is a keyword, return keyword token instead
      Entry* kwrd_entry =
        hashmap_retrieve(lexer->keywords, tok->value.ident);

      if (kwrd_entry) {
        free(tok->value.ident);
        tok->kind = TOKEN_KEYWORD;
        tok->value.keyword = (Keyword *)kwrd_entry->value;
      }
      return tok;
    }

    // tokenize operators and separators
    Token* tok = lexer_opsep(source);
    if (tok)
      return tok;
  }
  return token_create(TOKEN_EOF, source->cursor, source->line, 0);
}

/* --- public lexer api --- */
Lexer* lexer_create(void) {
  Lexer* lexer = malloc(sizeof(Lexer));
  lexer->sources = NULL;
  lexer->cache = NULL;
  lexer->keywords = hashmap_create();
  for (int i = 0; i < KWRD_END; ++i) {
    hashmap_insert(lexer->keywords, &(Entry) {
      .key = kwrd_map[i]->str,
      .value = (void *)kwrd_map[i]
    });
  }
  /* `sizeof` is reserved by this slice but is not in keyword.c's map;
     the Keyword is function-local and nothing dispatches on its kind */
  static Keyword kwrd_sizeof = { KWRD_END, "sizeof" };
  hashmap_insert(lexer->keywords, &(Entry) {
    .key = kwrd_sizeof.str,
    .value = (void *)&kwrd_sizeof
  });
  // TODO: implement incremental preprocessor
  lexer->macros = hashmap_create();
  // load pre defined macro map
  lexer->expand = NULL;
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

void lexer_destroy(Lexer* lexer) {
  Source* tmp = 0;
  if (lexer) {
    if (lexer->cache)
      token_destroy(lexer->cache);
    lexer_pp_reset(lexer);
    macro_table_destroy(lexer->pp_macros);
    lexer->pp_macros = NULL;
    lexer->pp_source = NULL;
    hashmap_destroy(lexer->keywords);
    hashmap_destroy(lexer->macros);
    list_destroy(lexer->expand);
    while ((tmp = list_fpop(&lexer->sources)) != (void *)-1)
      source_destroy(tmp);
    /* header paths outlive the sources that borrowed them */
    while ((tmp = list_fpop(&lexer->include_paths)) != (void *)-1)
      free(tmp);
    while (lexer->pending) {
      struct include_pending* next = lexer->pending->next;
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

int lexer_register(Lexer* lexer, Source* source) {
  return (lexer && source)
    ? list_fpush(&lexer->sources, source)
    : -1;
}

Token* lexer_get(Lexer* lexer) {
  Token* tok;
  if (lexer && lexer->sources) {
    if (lexer->cache) {
      tok = lexer->cache;
      lexer->cache = NULL;
      return tok;
    }
    Source* source = (Source *)list_top(lexer->sources);
    if (!source->is_ready)
      source_fill(source);

    tok = lexer_internal(lexer);
    if (tok->kind == TOKEN_EOF) {
      source = (Source *)list_fpop(&lexer->sources);
      if (source != (Source *)-1)
        source_destroy(source);
    }
    return tok;
  }
  return 0;
}

Token* lexer_peek(Lexer* lexer) {
  if (lexer->cache)
    return lexer->cache;

  lexer->cache = lexer_get(lexer);
  return lexer->cache;
}

void lexer_eat(Lexer* lexer) {
  free(lexer_get(lexer));
  return;
}

int lexer_advance(Lexer* lexer) {
  Token* tok;
  if (tok = lexer_get(lexer)) {
    int kind = tok->kind;
    free(tok);
    return kind;
  }
  return -1;
}

/* --- preprocessing token scan (C99 5.1.1.2 phases 1-3, 5.2.1.1, 6.4) --- */

/* C99 6.4.6 punctuators, longest spelling first so the first hit is the
   longest match; digraphs included */
static const char* const pp_punctuators[] = {
  "%:%:",
  "...", "<<=", ">>=",
  "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
  "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "##",
  "<:", ":>", "<%", "%>", "%:",
  "[", "]", "(", ")", "{", "}", ".", "&", "*", "+", "-", "~", "!",
  "/", "%", "<", ">", "=", "^", "|", "?", ":", ";", ",", "#",
  NULL
};

static void lexer_pp_reset(Lexer* lexer) {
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

static int lexer_pp_push(Lexer* lexer, Token* token) {
  if (lexer->pp_count == lexer->pp_capacity) {
    size_t capacity = lexer->pp_capacity ? lexer->pp_capacity * 2 : 64;
    Token** grown = realloc(lexer->pp_tokens, capacity * sizeof(Token*));
    if (!grown)
      return -1;
    lexer->pp_tokens = grown;
    lexer->pp_capacity = capacity;
  }
  lexer->pp_tokens[lexer->pp_count++] = token;
  return 0;
}

/* length of a universal character name at `i`, 0 when there is none */
static size_t pp_ucn_length(const char* text, size_t i, size_t n) {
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
static bool pp_is_ident_nondigit(const char* text, size_t i, size_t n) {
  unsigned char c = (unsigned char)text[i];
  if (isalpha(c) || c == '_' || c >= 0x80)
    return true;
  return pp_ucn_length(text, i, n) != 0;
}

static bool pp_is_digit(char c) {
  return isdigit((unsigned char)c) != 0;
}

/* C99 6.4.8 pp-number, unvalidated: the whole spelling is one token */
static size_t pp_scan_number(const char* text, size_t i, size_t n) {
  size_t j = i + 1;
  for (;;) {
    if (j + 1 < n
      && (text[j] == 'e' || text[j] == 'E' || text[j] == 'p' || text[j] == 'P')
      && (text[j + 1] == '+' || text[j + 1] == '-')) {
      j += 2;
      continue;
    }
    if (j < n && (pp_is_digit(text[j]) || text[j] == '.'
      || pp_is_ident_nondigit(text, j, n))) {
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
static size_t pp_scan_quoted(const char* text, size_t i, size_t n, char quote) {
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

static size_t pp_punctuator_length(const char* text, size_t i, size_t n) {
  for (int k = 0; pp_punctuators[k]; ++k) {
    size_t len = strlen(pp_punctuators[k]);
    if (i + len <= n && !strncmp(text + i, pp_punctuators[k], len))
      return len;
  }
  return 0;
}

bool lexer_pp_single_token(const char* text, size_t n, int* kind) {
  if (!text || n == 0)
    return false;

  char c = text[0];
  size_t end = 0;
  int found = TOKEN_PP_OTHER;

  if ((c == 'L' && n > 1 && (text[1] == '"' || text[1] == '\''))
    || c == '"' || c == '\'') {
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
  } else if (pp_is_digit(c)
    || (c == '.' && n > 1 && pp_is_digit(text[1]))) {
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

static int lexer_pp_fail(Source* source, size_t logical, const char* message) {
  int line = 1;
  int column = 1;
  source_position(source, source->phys_start[logical], &line, &column);
  return source_error(source, line, column, "%s", message);
}

int lexer_scan_pp(Lexer* lexer, Source* source) {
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

  const char* text = source->logical;
  size_t n = source->logical_size;
  bool space = false;
  bool line_start = true;

  for (size_t i = 0; i < n;) {
    char c = text[i];

    if (c == '\n') {
      Token* tok = token_create_pp(TOKEN_PP_NEWLINE, text + i, 1);
      if (!tok)
        return source_error(source, 1, 1, "out of memory while scanning");
      tok->phys_start = source->phys_start[i];
      tok->phys_end = source->phys_end[i];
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

    if ((c == 'L' && i + 1 < n && (text[i + 1] == '"' || text[i + 1] == '\''))
      || c == '"' || c == '\'') {
      size_t quote_at = (c == 'L') ? i + 1 : i;
      char quote = text[quote_at];
      size_t closed = pp_scan_quoted(text, quote_at, n, quote);
      if (!closed) {
        int status = lexer_pp_fail(source, start,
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
    } else if (pp_is_digit(c)
      || (c == '.' && i + 1 < n && pp_is_digit(text[i + 1]))) {
      end = pp_scan_number(text, i, n);
      kind = TOKEN_PP_NUMBER;
    } else {
      size_t len = pp_punctuator_length(text, i, n);
      end = i + (len ? len : 1);
      kind = len ? TOKEN_PP_PUNCTUATOR : TOKEN_PP_OTHER;
    }

    Token* tok = token_create_pp(kind, text + start, end - start);
    if (!tok)
      return source_error(source, 1, 1, "out of memory while scanning");
    tok->phys_start = source->phys_start[start];
    tok->phys_end = source->phys_end[end - 1];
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

const Token* lexer_next_pp(Lexer* lexer) {
  if (!lexer || lexer->pp_index >= lexer->pp_count)
    return NULL;
  return lexer->pp_tokens[lexer->pp_index++];
}

void lexer_pp_take(Lexer* lexer, Token** tokens, size_t count) {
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
extern int include_splice(Lexer* lexer);

int lexer_classify(Lexer* lexer) {
  if (!lexer)
    return -1;

  int spliced = include_splice(lexer);
  if (spliced != 0)
    return spliced;

  for (size_t i = 0; i < lexer->pp_count; ++i) {
    Token* tok = lexer->pp_tokens[i];
    if (!tok)
      return -1;

    switch (tok->kind) {
      case TOKEN_PP_IDENTIFIER: tok->cclass = TOKEN_CLASS_IDENT; break;
      case TOKEN_PP_NUMBER: tok->cclass = TOKEN_CLASS_NUMBER; break;
      case TOKEN_PP_CHARACTER: tok->cclass = TOKEN_CLASS_CHAR; break;
      case TOKEN_PP_STRING: tok->cclass = TOKEN_CLASS_STRING; break;
      case TOKEN_PP_PUNCTUATOR: tok->cclass = TOKEN_CLASS_PUNCT; break;
      case TOKEN_PP_NEWLINE: tok->cclass = TOKEN_CLASS_NEWLINE; break;
      default: tok->cclass = TOKEN_CLASS_OTHER; break;
    }

    /*
     * Keyword recognition is recorded but does not change the class name:
     * an identifier that happens to be a C99 keyword still classifies as an
     * identifier token, which is what the preprocessing probe reports.
     */
    tok->is_keyword = false;
    if (tok->cclass == TOKEN_CLASS_IDENT && lexer->keywords && tok->spelling) {
      Entry* entry = hashmap_retrieve(lexer->keywords, tok->spelling);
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

