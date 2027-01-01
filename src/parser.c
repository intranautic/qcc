#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/error.h"
#include "qcc/literal.h"
#include "qcc/parser.h"

/*
 * Recursive descent over the classified preprocessing token sequence held by
 * the lexer (C99 6.9 translation unit, 6.7 declarations, 6.7.5.3 function
 * declarators, 6.7.8 initializers, 6.8.2 blocks, 6.9.1 function definitions).
 *
 * Tokens stay owned by the lexer and are only borrowed by the nodes.  Every
 * node is appended to the parser registry exactly once, at allocation, so a
 * partially built tree is released completely by `parser_destroy`.
 *
 * Convention: a parse function returns NULL (or -1) after reporting a located
 * diagnostic, and `parser->failed` is set; callers must check `parser->failed`
 * before treating a NULL result as "nothing there".
 */

typedef struct {
  Node *head;
  Node *tail;
} NodeList;

static void list_append(NodeList *list, Node *node) {
  if (!node)
    return;

  node->next = NULL;
  if (list->head)
    list->tail->next = node;
  else
    list->head = node;
  list->tail = node;
  return;
}

/* ------------------------------------------------------------------ */
/* diagnostics                                                         */
/* ------------------------------------------------------------------ */

static Source *parser_source(Parser *parser) {
  return (parser && parser->lexer) ? parser->lexer->pp_source : NULL;
}

/* a short printable spelling of `token` for "found ..." diagnostic text */
static const char *parser_token_label(const Token *token, char *buffer,
                                      size_t size) {
  const char *spelling;
  size_t i;
  size_t out = 0;

  if (!token)
    return NULL;
  spelling = token->spelling;
  if (!spelling || !*spelling)
    return "?";
  for (i = 0; spelling[i] && out + 1 < size; i++) {
    unsigned char c = (unsigned char)spelling[i];
    if (out + 3 >= size)
      break;
    if (c < 0x20 || c == 0x7f)
      c = '?';
    buffer[out++] = (char)c;
  }
  if (spelling[i] && out + 4 <= size) {
    buffer[out++] = '.';
    buffer[out++] = '.';
    buffer[out++] = '.';
  }
  buffer[out] = '\0';
  return buffer;
}

static void parser_fail(Parser *parser, const Token *token, const char *fmt,
                        ...) {
  char message[256];
  va_list args;
  Source *source = parser_source(parser);

  /* the first diagnostic of a run is the one that matters */
  if (parser->failed)
    return;

  va_start(args, fmt);
  vsnprintf(message, sizeof message, fmt, args);
  va_end(args);

  /* like gcc/clang, expected-foo diagnostics name what was found instead */
  if (strncmp(message, "expected ", 9) == 0 && !strstr(message, " before ")) {
    size_t used = strlen(message);
    char label[48];
    if (token) {
      const char *found = parser_token_label(token, label, sizeof label);
      if (used < sizeof message)
        snprintf(message + used, sizeof message - used, " before '%s' token",
                 found ? found : "?");
    } else if (used < sizeof message) {
      snprintf(message + used, sizeof message - used, " before end of input");
    }
  }

  if (token) {
    qcc_error_token(source, token, "%s", message);
  } else {
    /* an EOF diagnostic reports the file of the last real token: a
       truncated header ends there, not in its includer */
    Lexer *lexer = parser->lexer;
    const Token *last = NULL;
    for (size_t k = lexer->pp_count; k > 0; --k) {
      const Token *candidate = lexer->pp_tokens[k - 1];
      if (candidate && candidate->kind != TOKEN_PP_NEWLINE) {
        last = candidate;
        break;
      }
    }
    if (last && last->origin && last->origin != source)
      source = last->origin;
    qcc_error_eof(source, "%s", message);
  }

  parser->failed = 1;
  return;
}

/* ------------------------------------------------------------------ */
/* type ownership                                                      */
/* ------------------------------------------------------------------ */

/*
 * The parser builds derived types (pointer, array, function, aggregate and
 * _Atomic copies) while parsing a declarator.  A successfully parsed type
 * that reaches semantics is adopted into Unit.owned_types, which sets
 * type->owned.  Everything else -- types discarded by a declarator rewrite,
 * types created before a parse error, and types referenced only by an
 * expression the AST later drops (an array-dimension sizeof type) -- has no
 * owner and would leak.  The parser therefore remembers the types it creates
 * and releases the ones semantics never adopted once the node registry has
 * been torn down.
 *
 * parser.h is public and unchanged, so the registry lives in a side table
 * keyed by Parser *.  Only types allocated by parser.c are recorded, never a
 * borrowed typedef or builtin singleton, and type_free does not recurse into
 * pointee/element/parameter types, so releasing one recorded type cannot
 * disturb another owner.
 */
typedef struct ParserTypeRegistry {
  Parser *parser;
  Type **types;
  size_t count;
  size_t capacity;
  struct ParserTypeRegistry *next;
} ParserTypeRegistry;

static ParserTypeRegistry *parser_type_registries;

static ParserTypeRegistry *parser_type_registry_find(Parser *parser) {
  ParserTypeRegistry *registry;

  for (registry = parser_type_registries; registry; registry = registry->next)
    if (registry->parser == parser)
      return registry;
  return NULL;
}

static void parser_track_type(Parser *parser, Type *type) {
  ParserTypeRegistry *registry;

  if (!parser || !type || type->builtin)
    return;
  registry = parser_type_registry_find(parser);
  if (!registry) {
    registry = (ParserTypeRegistry *)calloc(1, sizeof(*registry));
    if (!registry)
      return;
    registry->parser = parser;
    registry->next = parser_type_registries;
    parser_type_registries = registry;
  }
  if (registry->count == registry->capacity) {
    size_t capacity = registry->capacity ? registry->capacity * 2 : 32;
    Type **types =
        (Type **)realloc(registry->types, capacity * sizeof(Type *));

    if (!types)
      return;
    registry->types = types;
    registry->capacity = capacity;
  }
  registry->types[registry->count++] = type;
  return;
}

static void parser_release_types(Parser *parser) {
  ParserTypeRegistry **link = &parser_type_registries;

  while (*link) {
    ParserTypeRegistry *registry = *link;
    size_t i;

    if (registry->parser != parser) {
      link = &registry->next;
      continue;
    }
    for (i = 0; i < registry->count; i++) {
      Type *type = registry->types[i];
      if (type && !type->builtin && !type->owned)
        type_free(type);
    }
    *link = registry->next;
    free(registry->types);
    free(registry);
  }
  return;
}

static Type *parser_type_ptrto(Parser *parser, Type *base) {
  Type *type = type_ptrto(base);

  if (type)
    parser_track_type(parser, type);
  return type;
}

static Type *parser_type_array(Parser *parser, Type *base, int length) {
  Type *type = type_array(base, length);

  if (type)
    parser_track_type(parser, type);
  return type;
}

static Type *parser_type_func(Parser *parser, Type *return_type,
                              Type **params, int param_count, int has_proto) {
  Type *type = type_func(return_type, params, param_count, has_proto);

  if (type)
    parser_track_type(parser, type);
  return type;
}

static Type *parser_type_struct(Parser *parser) {
  Type *type = type_struct();

  if (type)
    parser_track_type(parser, type);
  return type;
}

static Type *parser_type_atomic(Parser *parser, Type *base) {
  Type *type = type_atomic(base);

  if (type && type != base)
    parser_track_type(parser, type);
  return type;
}

/* ------------------------------------------------------------------ */
/* token cursor                                                        */
/* ------------------------------------------------------------------ */

static void parser_sync(Parser *parser) {
  Lexer *lexer = parser->lexer;

  while (parser->index < lexer->pp_count &&
         lexer->pp_tokens[parser->index]->kind == TOKEN_PP_NEWLINE)
    parser->index++;
  return;
}

static const Token *parser_peek(Parser *parser) {
  parser_sync(parser);
  if (parser->index >= parser->lexer->pp_count)
    return NULL;
  return parser->lexer->pp_tokens[parser->index];
}

static const Token *parser_peek_next(Parser *parser) {
  size_t saved = parser->index;
  const Token *token;

  parser_sync(parser);
  if (parser->index >= parser->lexer->pp_count) {
    parser->index = saved;
    return NULL;
  }

  parser->index++;
  token = parser_peek(parser);
  parser->index = saved;
  return token;
}

static const Token *parser_take(Parser *parser) {
  const Token *token = parser_peek(parser);

  if (token)
    parser->index++;
  return token;
}

/* last consumed token, newline tokens are ignored */
static const Token *parser_last(Parser *parser) {
  Lexer *lexer = parser->lexer;
  size_t index = parser->index;

  while (index > 0) {
    index--;
    if (lexer->pp_tokens[index]->kind != TOKEN_PP_NEWLINE)
      return lexer->pp_tokens[index];
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* token classification helpers                                        */
/* ------------------------------------------------------------------ */

static int tok_is_punct(const Token *token, const char *text) {
  return token && token->cclass == TOKEN_CLASS_PUNCT && token->spelling &&
         strcmp(token->spelling, text) == 0;
}

static int tok_is_attribute(const Token *token) {
  if (!token || !token->spelling)
    return 0;
  return !strcmp(token->spelling, "__attribute__") ||
         !strcmp(token->spelling, "__attribute") ||
         !strcmp(token->spelling, "__declspec");
}

static void parser_skip_attributes(Parser *parser) {
  while (tok_is_attribute(parser_peek(parser))) {
    parser_take(parser);
    if (tok_is_punct(parser_peek(parser), "(")) {
      int depth = 0;
      const Token *token;
      do {
        token = parser_take(parser);
        if (!token)
          break;
        if (tok_is_punct(token, "("))
          depth++;
        else if (tok_is_punct(token, ")"))
          depth--;
      } while (depth > 0);
    }
  }
}

static int tok_is_keyword(const Token *token, const char *text) {
  return token && token->is_keyword && token->spelling &&
         strcmp(token->spelling, text) == 0;
}

/* an identifier that is not a keyword; identifiers are never assumed to be
   type names, so this is the only spelling a declarator name may have */
static int tok_is_ident(const Token *token) {
  return token && token->cclass == TOKEN_CLASS_IDENT && !token->is_keyword;
}

static int tok_matches(const Token *token, const char *const *table) {
  int i;

  if (!token || token->cclass != TOKEN_CLASS_PUNCT || !token->spelling)
    return 0;
  for (i = 0; table[i]; i++)
    if (strcmp(token->spelling, table[i]) == 0)
      return 1;
  return 0;
}

static const char *const decl_specifiers[] = {
    "void",   "char",   "short",    "int",   "long", "float",
    "double", "signed", "unsigned", "_Bool", NULL};

/* storage classes, function specifiers and qualifiers start declarations
   too; the specifier reader diagnoses the ones outside this slice */
static const char *const declaration_leads[] = {
    "static",   "extern", "register", "inline",   "typedef", "_Thread_local",
    "__thread", "const",  "volatile", "restrict", "_Atomic", NULL};

static const char *const type_qualifiers[] = {"const", "volatile", "restrict",
                                              "_Atomic", NULL};

static const char *const assignment_operators[] = {
    "=", "*=", "/=", "%=", "+=", "-=", "<<=", ">>=", "&=", "^=", "|=", NULL};

static const char *const unary_operators[] = {"+", "-",  "!",  "~", "*",
                                              "&", "++", "--", NULL};

/* keyword-table test shared by the declaration routers and the
   declarator readers */
static int tok_in_keywords(const Token *token, const char *const *table) {
  int i;

  if (!token || !token->is_keyword || !token->spelling)
    return 0;
  for (i = 0; table[i]; i++)
    if (strcmp(token->spelling, table[i]) == 0)
      return 1;
  return 0;
}

static int tok_is_msvc_int(const Token *token) {
  if (!tok_is_ident(token) || !token->spelling)
    return 0;
  return !strcmp(token->spelling, "__int8") ||
         !strcmp(token->spelling, "__int16") ||
         !strcmp(token->spelling, "__int32") ||
         !strcmp(token->spelling, "__int64");
}

static int tok_starts_declaration(Parser *parser, const Token *token) {
  if (!token)
    return 0;
  if (tok_is_attribute(token))
    return 1;
  if (tok_in_keywords(token, decl_specifiers) ||
      tok_in_keywords(token, declaration_leads) ||
      tok_is_msvc_int(token) ||
      tok_is_keyword(token, "struct") || tok_is_keyword(token, "union") ||
      tok_is_keyword(token, "enum"))
    return 1;
  if (parser && parser->tabref && parser->tabref->current &&
      tok_is_ident(token) && token->spelling &&
      scope_typedef_lookup(parser->tabref->current, token->spelling))
    return 1;
  return 0;
}

/* indexes into decl_specifiers[], in table order */
enum {
  SPEC_VOID,
  SPEC_CHAR,
  SPEC_SHORT,
  SPEC_INT,
  SPEC_LONG,
  SPEC_FLOAT,
  SPEC_DOUBLE,
  SPEC_SIGNED,
  SPEC_UNSIGNED,
  SPEC_BOOL
};

/*
 * 6.7.1/6.7.2: a declaration of this slice starts with a sequence of
 * specifier keywords that combines into one type.  `long` may appear
 * twice, `long double` is the only combination a floating specifier takes
 * part in, and every other clash is diagnosed at the specifier that
 * completes it.  Storage classes (`static`, `extern`) are consumed here
 * and diagnosed at the declaration in the checker; `typedef`, `inline`,
 * `register` and the type qualifiers are rejected as outside this slice.
 * In a parameter list (`in_params`) no storage class is accepted at all.
 * The first token of the sequence is returned for positions; the derived
 * type (a borrowed canonical predicate type) goes to *out_type.
 */
static Type *parse_struct_specifier(Parser *parser, int is_union);
static Type *parse_enum_specifier(Parser *parser);

static const Token *parse_decl_spec(Parser *parser, Type **out_type,
                                    const Token **out_storage,
                                    int *out_thread_local, int in_params) {
  static const unsigned never[] = {0x3FEu, 0x27Du, 0x273u, 0x263u, 0x227u,
                                   0x3DFu, 0x38Fu, 0x261u, 0x261u, 0x1FFu};
  const Token *first = NULL;
  const Token *storage_tok = NULL;
  unsigned seen = 0;
  int storage = 0;
  int thread_local = 0;
  int atomic = 0;
  int longs = 0;
  int i;
  Type *typedef_type = NULL;
  Type *aggregate_type = NULL;

  while (1) {
    const Token *token = parser_peek(parser);
    if (tok_is_attribute(token)) {
      parser_skip_attributes(parser);
      continue;
    }
    if (tok_is_msvc_int(token)) {
      int msvc_int = !strcmp(token->spelling, "__int8")
                         ? SPEC_CHAR
                         : !strcmp(token->spelling, "__int16")
                               ? SPEC_SHORT
                               : !strcmp(token->spelling, "__int32")
                                     ? SPEC_INT
                                     : SPEC_LONG;
      unsigned sign_bits = (1u << SPEC_SIGNED) | (1u << SPEC_UNSIGNED);
      if (aggregate_type || typedef_type || (seen & ~sign_bits)) {
        parser_fail(parser, token,
                    "two or more data types in declaration specifiers");
        return NULL;
      }
      if (msvc_int == SPEC_LONG)
        longs = 2;
      seen |= 1u << msvc_int;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (!seen && !aggregate_type && !typedef_type && tok_is_ident(token) &&
        token->spelling) {
      Type *found =
          scope_typedef_lookup(parser->tabref->current, token->spelling);
      if (found) {
        if (!first)
          first = token;
        typedef_type = found;
        parser_take(parser);
        continue;
      }
    }
    if (!token || !token->is_keyword || !token->spelling)
      break;
    if (tok_is_keyword(token, "_Atomic")) {
      if (tok_is_punct(parser_peek_next(parser), "(")) {
        Type *inner = NULL;
        parser_take(parser);
        parser_take(parser);
        if (!parse_decl_spec(parser, &inner, NULL, NULL, 0))
          return NULL;
        while (tok_is_punct(parser_peek(parser), "*")) {
          parser_take(parser);
          inner = parser_type_ptrto(parser, inner);
          if (!inner) {
            parser_fail(parser, token, "out of memory");
            return NULL;
          }
        }
        while (tok_in_keywords(parser_peek(parser), type_qualifiers))
          parser_take(parser);
        if (!tok_is_punct(parser_peek(parser), ")")) {
          parser_fail(parser, parser_peek(parser),
                      "expected ')' after _Atomic type name");
          return NULL;
        }
        parser_take(parser);
        if (aggregate_type || seen || typedef_type) {
          parser_fail(parser, token,
                      "two or more data types in declaration specifiers");
          return NULL;
        }
        aggregate_type = parser_type_atomic(parser, inner);
        if (!aggregate_type) {
          parser_fail(parser, token, "out of memory");
          return NULL;
        }
        if (!first)
          first = token;
        continue;
      }
      atomic = 1;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "_Thread_local") ||
        tok_is_keyword(token, "__thread")) {
      if (in_params) {
        parser_fail(parser, token, "storage class specified for parameter");
        return NULL;
      }
      if (thread_local) {
        parser_fail(
            parser, token,
            "multiple thread-local specifiers in declaration specifiers");
        return NULL;
      }
      thread_local = 1;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "static") || tok_is_keyword(token, "extern")) {
      if (in_params) {
        parser_fail(parser, token, "storage class specified for parameter");
        return NULL;
      }
      if (storage) {
        parser_fail(parser, token,
                    "multiple storage classes in declaration specifiers");
        return NULL;
      }
      storage = tok_is_keyword(token, "static") ? 1 : 2;
      storage_tok = token;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "register")) {
      if (in_params) {
        parser_fail(parser, token, "storage class specified for parameter");
        return NULL;
      }
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "typedef")) {
      if (in_params) {
        parser_fail(parser, token, "storage class specified for parameter");
        return NULL;
      }
      if (storage) {
        parser_fail(parser, token,
                    "multiple storage classes in declaration specifiers");
        return NULL;
      }
      storage = 3;
      storage_tok = token;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "inline")) {
      if (!storage_tok)
        storage_tok = token;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_in_keywords(token, type_qualifiers)) {
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }
    if (tok_is_keyword(token, "struct") || tok_is_keyword(token, "union") ||
        tok_is_keyword(token, "enum")) {
      int is_union = tok_is_keyword(token, "union");
      if (seen || typedef_type || aggregate_type) {
        parser_fail(parser, token,
                    "two or more data types in declaration specifiers");
        return NULL;
      }
      if (!first)
        first = token;
      if (tok_is_keyword(token, "enum"))
        aggregate_type = parse_enum_specifier(parser);
      else
        aggregate_type = parse_struct_specifier(parser, is_union);
      if (!aggregate_type)
        return NULL;
      continue;
    }
    if (aggregate_type && tok_in_keywords(token, decl_specifiers)) {
      parser_fail(parser, token,
                  "two or more data types in declaration specifiers");
      return NULL;
    }
    if (!tok_in_keywords(token, decl_specifiers))
      break;
    for (i = 0; i < 10; i++)
      if (tok_is_keyword(token, decl_specifiers[i]))
        break;
    if (i >= 10)
      break;
    unsigned bit = 1u << i;
    parser_take(parser);
    if (!first)
      first = token;
    if (i == SPEC_LONG) {
      if (longs == 2 || (seen & never[SPEC_LONG]) ||
          ((seen & (1u << SPEC_DOUBLE)) && longs == 1)) {
        parser_fail(parser, token,
                    longs == 2
                        ? "too many 'long' specifiers"
                        : "two or more data types in declaration specifiers");
        return NULL;
      }
      longs++;
    } else if (i == SPEC_SIGNED || i == SPEC_UNSIGNED) {
      if (seen & ((1u << SPEC_SIGNED) | (1u << SPEC_UNSIGNED))) {
        parser_fail(parser, token,
                    "both 'signed' and 'unsigned' in declaration specifiers");
        return NULL;
      }
    } else if ((i == SPEC_DOUBLE && longs > 1) || (seen & bit) ||
               (seen & never[i])) {
      parser_fail(parser, token,
                  "two or more data types in declaration specifiers");
      return NULL;
    }
    seen |= bit;
  }

  if (!first) {
    parser_fail(parser, parser_peek(parser),
                "expected a type specifier in the declaration specifiers");
    return NULL;
  }
  if (!seen && !typedef_type && !aggregate_type) {
    parser_fail(parser, first,
                "expected a type specifier in the declaration specifiers");
    return NULL;
  }
  if (aggregate_type) {
    *out_type = aggregate_type;
  } else if (typedef_type) {
    *out_type = typedef_type;
  } else if (seen & (1u << SPEC_VOID))
    *out_type = pred_void;
  else if (seen & (1u << SPEC_FLOAT))
    *out_type = pred_float;
  else if (seen & (1u << SPEC_DOUBLE))
    *out_type = longs ? pred_ldouble : pred_double;
  else if (seen & (1u << SPEC_BOOL))
    *out_type = pred_bool;
  else if (seen & (1u << SPEC_CHAR))
    *out_type = (seen & (1u << SPEC_UNSIGNED)) ? pred_uchar : pred_char;
  else if (seen & (1u << SPEC_SHORT))
    *out_type = (seen & (1u << SPEC_UNSIGNED)) ? pred_ushort : pred_short;
  else if (longs == 2)
    *out_type = (seen & (1u << SPEC_UNSIGNED)) ? pred_ullong : pred_llong;
  else if (longs == 1)
    *out_type = (seen & (1u << SPEC_UNSIGNED)) ? pred_ulong : pred_long;
  else
    *out_type = (seen & (1u << SPEC_UNSIGNED)) ? pred_uint : pred_int;
  if (atomic && *out_type) {
    Type *marked = parser_type_atomic(parser, *out_type);
    if (!marked) {
      parser_fail(parser, first, "out of memory");
      return NULL;
    }
    *out_type = marked;
  }
  if (out_storage)
    *out_storage = storage_tok;
  if (out_thread_local)
    *out_thread_local = thread_local;
  return first;
}

static int binary_precedence(const Token *token) {
  const char *spelling;

  if (!token || token->cclass != TOKEN_CLASS_PUNCT || !token->spelling)
    return 0;

  spelling = token->spelling;
  if (strcmp(spelling, "||") == 0)
    return 1;
  if (strcmp(spelling, "&&") == 0)
    return 2;
  if (strcmp(spelling, "|") == 0)
    return 3;
  if (strcmp(spelling, "^") == 0)
    return 4;
  if (strcmp(spelling, "&") == 0)
    return 5;
  if (strcmp(spelling, "==") == 0 || strcmp(spelling, "!=") == 0)
    return 6;
  if (strcmp(spelling, "<") == 0 || strcmp(spelling, ">") == 0 ||
      strcmp(spelling, "<=") == 0 || strcmp(spelling, ">=") == 0)
    return 7;
  if (strcmp(spelling, "<<") == 0 || strcmp(spelling, ">>") == 0)
    return 8;
  if (strcmp(spelling, "+") == 0 || strcmp(spelling, "-") == 0)
    return 9;
  if (strcmp(spelling, "*") == 0 || strcmp(spelling, "/") == 0 ||
      strcmp(spelling, "%") == 0)
    return 10;
  return 0;
}

/* ------------------------------------------------------------------ */
/* node registry                                                       */
/* ------------------------------------------------------------------ */

static void parser_release_nodes(Parser *parser) {
  ast_destroy_all(parser->nodes, parser->node_count);
  parser->node_count = 0;
  return;
}

static int parser_register(Parser *parser, Node *node) {
  if (parser->node_count == parser->node_capacity) {
    size_t capacity = parser->node_capacity ? parser->node_capacity * 2 : 64;
    Node **nodes = (Node **)realloc(parser->nodes, capacity * sizeof(Node *));

    if (!nodes)
      return 0;
    parser->nodes = nodes;
    parser->node_capacity = capacity;
  }

  parser->nodes[parser->node_count++] = node;
  return 1;
}

static void node_span_end(Node *node, const Token *end) {
  if (node && end) {
    node->end_line = end->end_line;
    node->end_column = end->end_column;
  }
  return;
}

static Node *parser_node(Parser *parser, int kind, const Token *start) {
  Node *node = (Node *)calloc(1, sizeof(Node));

  if (!node) {
    parser_fail(parser, start, "out of memory");
    return NULL;
  }

  node->kind = kind;
  if (start) {
    node->line = start->line;
    node->column = start->column;
    node->end_line = start->end_line;
    node->end_column = start->end_column;
    node->origin = start->origin;
  }

  if (!parser_register(parser, node)) {
    free(node);
    parser_fail(parser, start, "out of memory");
    return NULL;
  }
  return node;
}

/* ------------------------------------------------------------------ */
/* expectations                                                        */
/* ------------------------------------------------------------------ */

static const Token *parser_expect_punct(Parser *parser, const char *text,
                                        const char *message) {
  const Token *token = parser_peek(parser);

  if (tok_is_punct(token, text))
    return parser_take(parser);

  parser_fail(parser, token, "%s", message);
  return NULL;
}

static const Token *parser_expect_keyword(Parser *parser, const char *text,
                                          const char *message) {
  const Token *token = parser_peek(parser);

  if (tok_is_keyword(token, text))
    return parser_take(parser);

  parser_fail(parser, token, "%s", message);
  return NULL;
}

/* ------------------------------------------------------------------ */
/* grammar                                                             */
/* ------------------------------------------------------------------ */

static Node *parse_expression(Parser *parser);
static Node *parse_assignment_expression(Parser *parser);
static Node *parse_conditional_expression(Parser *parser);
static Node *parse_binary_expression(Parser *parser, int min_precedence);
static Node *parse_initializer(Parser *parser);
static Node *parse_unary_expression(Parser *parser);
static Node *parse_postfix_expression(Parser *parser);
static Node *parse_primary_expression(Parser *parser);
static Node *parse_statement(Parser *parser);
static Node *parse_block(Parser *parser);
static int parser_eval_const(Parser *parser, Node *node, int64_t *out);

static int parser_string_init_count(const Token *tok) {
  DecodedString decoded;
  int count;
  if (!tok || !tok->spelling)
    return -1;
  if (literal_decode_string(tok->spelling, &decoded) != LITERAL_OK)
    return -1;
  count = (int)decoded.units + 1;
  literal_decoded_string_free(&decoded);
  return count;
}

static Type *parser_infer_array_length(Parser *parser, Type *type, Node *init) {
  Node *elt;
  int max = 0;
  int cursor = 0;
  if (!type || !(type->kind & TYPE_ARRAY) || type->ty_array.length != 0 ||
      !init)
    return type;
  if (init->kind == NODE_STRING) {
    int len = parser_string_init_count(init->v.value);
    if (len < 0)
      return type;
    max = len;
  } else if (init->kind == NODE_INITIALIZER) {
    for (elt = init->init.elements; elt; elt = elt->next) {
      int idx = cursor;
      Node *des = elt->init.designators;
      if (des && des->kind == NODE_SUBSCRIPT) {
        int64_t iv = 0;
        if (parser && parser_eval_const(parser, des->e.lhs, &iv) == 0 &&
            iv >= 0)
          idx = (int)iv;
      }
      if (idx + 1 > max)
        max = idx + 1;
      cursor = idx + 1;
    }
  } else {
    return type;
  }
  type->ty_array.length = max;
  if (type->ty_array.atype && type->ty_array.atype->size > 0)
    type->size = type->ty_array.atype->size * max;
  return type;
}

static int parse_declaration(Parser *parser, const Token *spec, Type *spec_type,
                             const Token *storage_tok, int thread_local,
                             int external, NodeList *out);

/* 6.7.5: the '(' has already been consumed.  A parameter is a specifier
   sequence with a declarator of this slice: plain `*` chains and a name.
   `*out_has_proto` records whether the list gives the parameter types:
   `()` alone is an old-style empty list, `(void)` and a named list are
   prototypes. */
static Node *parse_parameter_list(Parser *parser, int *out_has_proto,
                                  int *out_variadic);

typedef enum { DOP_PTR, DOP_ARRAY, DOP_FUNC } DeclOpKind;
typedef struct {
  DeclOpKind kind;
  int length;
  Node *params;
  int has_proto;
  int variadic;
} DeclOp;
typedef struct {
  const Token *name;
  Node *params;
  int is_function;
  Type *type;
} ParsedDecl;

static Type *parser_member_type(Type *comp, const Token *member) {
  Field *f;
  if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION)) || !member ||
      !member->spelling)
    return NULL;
  for (f = comp->ty_comp.fields; f; f = f->next) {
    if (f->name && f->name->spelling &&
        !strcmp(f->name->spelling, member->spelling))
      return f->type;
    if (!f->name && f->type && (f->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
      Type *nested = parser_member_type(f->type, member);
      if (nested)
        return nested;
    }
  }
  return NULL;
}

static Type *parser_expr_type(Parser *parser, Node *node) {
  if (!node)
    return NULL;
  if (node->type)
    return node->type;
  switch (node->kind) {
  case NODE_CONST:
    return pred_int;
  case NODE_IDENT: {
    Symbol *sym;
    if (!parser || !node->ident.name)
      return NULL;
    sym = scope_lookup(parser->tabref->current, (Token *)node->ident.name);
    return sym ? sym->type : NULL;
  }
  case NODE_ACCESS: {
    Type *object = parser_expr_type(parser, node->access.object);
    int arrow = node->access.op && node->access.op->spelling &&
                !strcmp(node->access.op->spelling, "->");
    if (!object)
      return NULL;
    if (arrow) {
      if (!(object->kind & TYPE_POINTER))
        return NULL;
      object = object->ty_ptr;
    }
    return parser_member_type(object, node->access.member);
  }
  case NODE_SUBSCRIPT: {
    Type *left = parser_expr_type(parser, node->e.lhs);
    if (!left)
      return NULL;
    if (left->kind & TYPE_ARRAY)
      return left->ty_array.atype;
    if (left->kind & TYPE_POINTER)
      return left->ty_ptr;
    return NULL;
  }
  case NODE_UNARY: {
    const char *op = node->e.op ? node->e.op->spelling : NULL;
    Type *operand = parser_expr_type(parser, node->e.lhs);
    if (op && !strcmp(op, "*") && operand && (operand->kind & TYPE_POINTER))
      return operand->ty_ptr;
    return NULL;
  }
  default:
    return NULL;
  }
}

static int parser_const_ident(void *ctx, const Node *node, int64_t *out) {
  Parser *parser = (Parser *)ctx;
  const Token *name = node ? node->ident.name : NULL;
  Symbol *sym;
  if (!parser || !name || !name->spelling)
    return -1;
  sym = scope_lookup(parser->tabref->current, (Token *)name);
  if (sym && sym->is_enum_const) {
    *out = (int64_t)sym->enum_value;
    return 0;
  }
  return -1;
}

static const Type *parser_const_sizeof_type(void *ctx, const Node *node) {
  Parser *parser = (Parser *)ctx;
  if (!parser || !node || !node->e.lhs)
    return NULL;
  return parser_expr_type(parser, node->e.lhs);
}

static int parser_eval_const(Parser *parser, Node *node, int64_t *out) {
  ConstResolver resolver;
  if (!node || !out)
    return -1;
  resolver.ctx = parser;
  resolver.ident = parser_const_ident;
  resolver.sizeof_type = parser_const_sizeof_type;
  return const_eval_int(node, &resolver,
                        CONST_ALLOW_CASTS | CONST_TERNARY_SHORT, out, NULL)
             ? 0
             : -1;
}

static int parse_declarator_ops(Parser *parser, int allow_abstract,
                                const Token **name_out, DeclOp *ops,
                                size_t *nops, size_t cap) {
  int nptr = 0;
  const Token *name = NULL;
  *name_out = NULL;
  parser_skip_attributes(parser);
  while (tok_is_punct(parser_peek(parser), "*")) {
    parser_take(parser);
    nptr++;
    while (tok_in_keywords(parser_peek(parser), type_qualifiers))
      parser_take(parser);
  }
  parser_skip_attributes(parser);
  const Token *token = parser_peek(parser);
  if (!token) {
    parser_fail(parser, NULL, "expected declarator");
    return -1;
  }
  if (tok_is_punct(token, "(")) {
    const Token *next = parser_peek_next(parser);
    int grouped =
        !allow_abstract || (next && !tok_starts_declaration(parser, next) &&
                            !tok_is_punct(next, ")"));
    if (grouped) {
      parser_take(parser);
      if (parse_declarator_ops(parser, allow_abstract, &name, ops, nops, cap) !=
          0)
        return -1;
      if (!tok_is_punct(parser_peek(parser), ")")) {
        parser_fail(parser, parser_peek(parser), "expected ')'");
        return -1;
      }
      parser_take(parser);
    }
  } else if (tok_is_ident(token)) {
    name = parser_take(parser);
  } else if (!allow_abstract) {
    parser_fail(parser, token, "expected identifier");
    return -1;
  }

  for (;;) {
    token = parser_peek(parser);
    if (tok_is_punct(token, "[")) {
      int length = 0;
      parser_take(parser);
      if (tok_is_punct(parser_peek(parser), "]")) {
        parser_take(parser);
      } else {
        Node *dim = parse_conditional_expression(parser);
        int64_t dim_value = 0;
        if (!dim || parser->failed)
          return -1;
        if (parser_eval_const(parser, dim, &dim_value) != 0 || dim_value < 0) {
          parser_fail(parser, token,
                      "array size must be a constant integer expression");
          return -1;
        }
        length = (int)dim_value;
        if (!tok_is_punct(parser_peek(parser), "]")) {
          parser_fail(parser, parser_peek(parser), "expected ']'");
          return -1;
        }
        parser_take(parser);
      }
      if (*nops >= cap) {
        parser_fail(parser, token, "declarator nesting is too deep");
        return -1;
      }
      ops[*nops] = (DeclOp){DOP_ARRAY, length, NULL, 0, 0};
      (*nops)++;
      continue;
    }
    if (tok_is_punct(token, "(")) {
      int has_proto = 0, variadic = 0;
      parser_take(parser);
      Node *params = parse_parameter_list(parser, &has_proto, &variadic);
      if (parser->failed)
        return -1;
      if (*nops >= cap) {
        parser_fail(parser, token, "declarator nesting is too deep");
        return -1;
      }
      ops[*nops] = (DeclOp){DOP_FUNC, 0, params, has_proto, variadic};
      (*nops)++;
      continue;
    }
    break;
  }
  int ptr_len = (int)(*nops) + nptr;
  if ((size_t)ptr_len > cap) {
    parser_fail(parser, token ? token : parser_last(parser),
                "declarator nesting is too deep");
    return -1;
  }
  for (int i = 0; i < nptr; i++) {
    ops[*nops] = (DeclOp){DOP_PTR, 0, NULL, 0, 0};
    (*nops)++;
  }
  *name_out = name;
  return 0;
}

static int parse_declarator(Parser *parser, Type *base, int allow_abstract,
                            ParsedDecl *out) {
  DeclOp ops[64];
  size_t nops = 0;
  const Token *name = NULL;
  if (!out)
    return -1;
  memset(out, 0, sizeof(*out));
  if (parse_declarator_ops(parser, allow_abstract, &name, ops, &nops,
                           sizeof(ops) / sizeof(ops[0])) != 0)
    return -1;
  Type *type = base;
  for (size_t k = nops; k > 0; k--) {
    DeclOp *op = &ops[k - 1];
    if (op->kind == DOP_PTR) {
      Type *next = parser_type_ptrto(parser, type);
      if (!next) {
        parser_fail(parser, parser_last(parser), "out of memory");
        return -1;
      }
      type = next;
    } else if (op->kind == DOP_ARRAY) {
      Type *next = parser_type_array(parser, type, op->length);
      if (!next) {
        parser_fail(parser, parser_last(parser), "out of memory");
        return -1;
      }
      type = next;
    } else if (op->kind == DOP_FUNC) {
      size_t count = 0;
      for (Node *p = op->params; p; p = p->next)
        count++;
      Type **ptypes = count ? calloc(count, sizeof(*ptypes)) : NULL;
      if (count && !ptypes) {
        parser_fail(parser, parser_last(parser), "out of memory");
        return -1;
      }
      size_t idx = 0;
      for (Node *p = op->params; p; p = p->next)
        ptypes[idx++] = p->type;
      Type *fn = parser_type_func(parser, type, ptypes, (int)count,
                                  op->has_proto);
      free(ptypes);
      if (!fn) {
        parser_fail(parser, parser_last(parser), "out of memory");
        return -1;
      }
      fn->ty_func.is_variadic = op->variadic;
      type = fn;
    }
  }
  out->name = name;
  out->type = type;
  if (nops > 0 && ops[0].kind == DOP_FUNC) {
    out->is_function = 1;
    out->params = ops[0].params;
  }
  return 0;
}

static Type *parse_struct_specifier(Parser *parser, int is_union) {
  const Token *keyword = parser_take(parser);
  const Token *tag = NULL;
  Type *type = NULL;
  Field *tail = NULL;
  int field_index = 0;

  if (!keyword)
    return NULL;
  if (tok_is_ident(parser_peek(parser)))
    tag = parser_take(parser);
  if (tag) {
    type = scope_typedef_lookup(parser->tabref->tag, tag->spelling);
    if (type && !is_union && type->kind != TYPE_STRUCT) {
      parser_fail(parser, tag,
                  "'struct' tag '%.*s' already used for another type",
                  (int)strlen(tag->spelling), tag->spelling);
      return NULL;
    }
    if (type && is_union && type->kind != TYPE_UNION) {
      parser_fail(parser, tag,
                  "'union' tag '%.*s' already used for another type",
                  (int)strlen(tag->spelling), tag->spelling);
      return NULL;
    }
  }
  if (!tok_is_punct(parser_peek(parser), "{")) {
    if (!type) {
      type = parser_type_struct(parser);
      if (!type) {
        parser_fail(parser, keyword, "out of memory");
        return NULL;
      }
      if (is_union)
        type->kind = TYPE_UNION;
      type->align = 1;
      if (tag && scope_typedef_install(parser->tabref->tag, tag->spelling,
                                       type) != 0) {
        parser_fail(parser, tag, "out of memory");
        return NULL;
      }
    }
    return type;
  }
  if (!type) {
    type = parser_type_struct(parser);
    if (!type) {
      parser_fail(parser, keyword, "out of memory");
      return NULL;
    }
    if (is_union)
      type->kind = TYPE_UNION;
    type->align = 1;
    if (tag &&
        scope_typedef_install(parser->tabref->tag, tag->spelling, type) != 0) {
      parser_fail(parser, tag, "out of memory");
      return NULL;
    }
  }
  if (type->ty_comp.fields) {
    parser_fail(parser, keyword, "redefinition of aggregate type");
    return NULL;
  }
  const Token *open = parser_take(parser); /* '{' */
  while (1) {
    const Token *token = parser_peek(parser);
    Type *base = NULL;
    const Token *storage_tok = NULL;
    const Token *spec;
    if (!token) {
      parser_fail(parser, NULL, "expected '}'");
      if (open)
        qcc_error_note_token(parser_source(parser), open,
                             "to match this '{' here");
      return NULL;
    }
    if (tok_is_punct(token, "}")) {
      parser_take(parser);
      break;
    }
    int member_thread_local = 0;
    spec =
        parse_decl_spec(parser, &base, &storage_tok, &member_thread_local, 0);
    if (!spec)
      return NULL;
    parser_skip_attributes(parser);
    if (storage_tok || member_thread_local) {
      parser_fail(parser, storage_tok ? storage_tok : parser_last(parser),
                  "storage class specified in aggregate member declaration");
      return NULL;
    }
    if (!base) {
      parser_fail(parser, token, "expected a type specifier");
      return NULL;
    }
    for (;;) {
      ParsedDecl decl;
      Field *field;
      int allow_abstract = tok_is_punct(parser_peek(parser), ":") ||
                           tok_is_punct(parser_peek(parser), ";") ||
                           tok_is_punct(parser_peek(parser), ",");
      if (parse_declarator(parser, base, allow_abstract, &decl) != 0)
        return NULL;
      parser_skip_attributes(parser);
      if (decl.is_function) {
        parser_fail(parser, spec, "function declared as aggregate member");
        return NULL;
      }
      field = calloc(1, sizeof(*field));
      if (!field) {
        parser_fail(parser, spec, "out of memory");
        return NULL;
      }
      field->type = decl.type;
      field->name = decl.name;
      field->index = field_index++;
      if (tok_is_punct(parser_peek(parser), ":")) {
        Node *width;
        int64_t bits = 0;
        parser_take(parser);
        width = parse_conditional_expression(parser);
        if (!width || parser->failed)
          return NULL;
        if (parser_eval_const(parser, width, &bits) != 0 || bits < 0) {
          parser_fail(parser, spec,
                      "bit-field width is not a constant integer expression");
          return NULL;
        }
        field->bitfield.length = (int)bits;
      }
      if (tail)
        tail->next = field;
      else
        type->ty_comp.fields = field;
      tail = field;
      if (tok_is_punct(parser_peek(parser), ",")) {
        parser_take(parser);
        continue;
      }
      break;
    }
    if (!parser_expect_punct(parser, ";",
                             "expected ';' after aggregate member"))
      return NULL;
  }
  {
    int bits = 0, size = 0, align = 1;
    for (Field *f = type->ty_comp.fields; f; f = f->next) {
      int fa = f->type ? f->type->align : 1;
      int fs = f->type ? f->type->size : 0;
      int is_bitfield = f->bitfield.length > 0 ||
                        (!f->name && f->type &&
                         !(f->type->kind & (TYPE_STRUCT | TYPE_UNION)));
      if (fa < 1)
        fa = 1;
      if (fs < 0)
        fs = 0;
      f->align = fa;
      if (is_union) {
        f->offset = 0;
        if (is_bitfield)
          f->bitfield.offset = 0;
        if (fs > size)
          size = fs;
        if ((!is_bitfield || f->name) && fa > align)
          align = fa;
      } else if (is_bitfield) {
        int width = f->bitfield.length;
        int base_bits = fs > 0 ? fs * 8 : 32;
        if (width == 0) {
          bits = ((bits + base_bits - 1) / base_bits) * base_bits;
          f->offset = bits / 8;
          f->bitfield.offset = 0;
        } else {
          int unit_start = (bits / base_bits) * base_bits;
          if (bits - unit_start + width > base_bits)
            bits = unit_start + base_bits;
          unit_start = (bits / base_bits) * base_bits;
          f->offset = unit_start / 8;
          f->bitfield.offset = bits - unit_start;
          bits += width;
        }
        if (f->name && fa > align)
          align = fa;
      } else {
        bits = (bits + 7) & ~7;
        bits = ((bits + fa * 8 - 1) / (fa * 8)) * (fa * 8);
        f->offset = bits / 8;
        bits += fs * 8;
        if (fa > align)
          align = fa;
      }
    }
    if (!is_union) {
      size = (bits + 7) / 8;
      size = (size + align - 1) & ~(align - 1);
    }
    type->size = size;
    type->align = align;
  }
  return type;
}

static Type *parse_enum_specifier(Parser *parser) {
  const Token *keyword = parser_take(parser);
  const Token *tag = NULL;
  Type *type = NULL;
  int64_t next_value = 0;

  if (!keyword)
    return NULL;
  if (tok_is_ident(parser_peek(parser)))
    tag = parser_take(parser);
  if (tag) {
    type = scope_typedef_lookup(parser->tabref->tag, tag->spelling);
    if (type && type->kind != TYPE_ENUM) {
      parser_fail(parser, tag, "tag '%.*s' already used for another type",
                  (int)strlen(tag->spelling), tag->spelling);
      return NULL;
    }
  }
  if (!tok_is_punct(parser_peek(parser), "{")) {
    if (!type) {
      type = parser_type_struct(parser);
      if (!type) {
        parser_fail(parser, keyword, "out of memory");
        return NULL;
      }
      type->kind = TYPE_ENUM;
      type->size = pred_int ? pred_int->size : 4;
      type->align = pred_int ? pred_int->align : 4;
      type->sign = 1;
      if (tag && scope_typedef_install(parser->tabref->tag, tag->spelling,
                                       type) != 0) {
        parser_fail(parser, tag, "out of memory");
        return NULL;
      }
    }
    return type;
  }
  if (!type) {
    type = parser_type_struct(parser);
    if (!type) {
      parser_fail(parser, keyword, "out of memory");
      return NULL;
    }
    type->kind = TYPE_ENUM;
    type->size = pred_int ? pred_int->size : 4;
    type->align = pred_int ? pred_int->align : 4;
    type->sign = 1;
    if (tag &&
        scope_typedef_install(parser->tabref->tag, tag->spelling, type) != 0) {
      parser_fail(parser, tag, "out of memory");
      return NULL;
    }
  }
  const Token *open = parser_take(parser); /* '{' */
  while (1) {
    const Token *name = parser_peek(parser);
    int64_t value = next_value;
    Symbol *sym;
    if (!name) {
      parser_fail(parser, NULL, "expected '}'");
      if (open)
        qcc_error_note_token(parser_source(parser), open,
                             "to match this '{' here");
      return NULL;
    }
    if (tok_is_punct(name, "}")) {
      parser_take(parser);
      break;
    }
    if (!tok_is_ident(name)) {
      parser_fail(parser, name, "expected enumerator identifier");
      return NULL;
    }
    parser_take(parser);
    if (scope_lookup_local(parser->tabref->current, (Token *)name)) {
      parser_fail(parser, name, "redefinition of '%.*s'",
                  (int)strlen(name->spelling), name->spelling);
      return NULL;
    }
    if (tok_is_punct(parser_peek(parser), "=")) {
      Node *expr;
      parser_take(parser);
      expr = parse_conditional_expression(parser);
      if (!expr || parser->failed)
        return NULL;
      if (parser_eval_const(parser, expr, &value) != 0) {
        parser_fail(parser, name,
                    "enumerator value is not a constant integer expression");
        return NULL;
      }
    }
    sym = symbol_create(STORE_AUTO, pred_int, (Token *)name);
    if (!sym) {
      parser_fail(parser, name, "out of memory");
      return NULL;
    }
    sym->is_enum_const = true;
    sym->enum_value = (long long)value;
    if (symtab_install(parser->tabref, sym) < 0) {
      parser_fail(parser, name, "out of memory");
      return NULL;
    }
    next_value = value + 1;
    if (tok_is_punct(parser_peek(parser), ",")) {
      parser_take(parser);
      continue;
    }
    if (!tok_is_punct(parser_peek(parser), "}")) {
      parser_fail(parser, parser_peek(parser), "expected ',' or '}'");
      return NULL;
    }
  }
  return type;
}

static Node *parse_initializer(Parser *parser) {
  const Token *open = parser_peek(parser);
  Node *list;
  NodeList elems = {NULL, NULL};

  if (!tok_is_punct(open, "{")) {
    parser_fail(parser, open, "expected '{'");
    return NULL;
  }
  parser_take(parser);
  list = parser_node(parser, NODE_INITIALIZER, open);
  if (!list)
    return NULL;
  for (;;) {
    const Token *token = parser_peek(parser);
    Node *elem;
    NodeList desig = {NULL, NULL};
    int saw_desig = 0;

    if (!token) {
      parser_fail(parser, NULL, "expected '}'");
      if (open)
        qcc_error_note_token(parser_source(parser), open,
                             "to match this '{' here");
      return NULL;
    }
    if (tok_is_punct(token, "}")) {
      parser_take(parser);
      break;
    }
    elem = parser_node(parser, NODE_INITIALIZER, token);
    if (!elem)
      return NULL;
    for (;;) {
      const Token *p = parser_peek(parser);
      if (tok_is_punct(p, ".")) {
        const Token *dot = parser_take(parser);
        const Token *member = parser_peek(parser);
        Node *d;
        if (!tok_is_ident(member)) {
          parser_fail(parser, member, "expected member name after '.'");
          return NULL;
        }
        parser_take(parser);
        d = parser_node(parser, NODE_ACCESS, dot);
        if (!d)
          return NULL;
        d->access.op = dot;
        d->access.member = member;
        list_append(&desig, d);
        saw_desig = 1;
        continue;
      }
      if (tok_is_punct(p, "[")) {
        const Token *lb = parser_take(parser);
        Node *idx = parse_conditional_expression(parser);
        Node *d;
        if (!idx || parser->failed)
          return NULL;
        if (!parser_expect_punct(parser, "]", "expected ']'"))
          return NULL;
        d = parser_node(parser, NODE_SUBSCRIPT, lb);
        if (!d)
          return NULL;
        d->e.op = lb;
        d->e.lhs = idx;
        list_append(&desig, d);
        saw_desig = 1;
        continue;
      }
      break;
    }
    if (saw_desig) {
      if (!parser_expect_punct(parser, "=", "expected '=' after designator"))
        return NULL;
    }
    elem->init.designators = desig.head;
    if (tok_is_punct(parser_peek(parser), "{")) {
      elem->init.value = parse_initializer(parser);
    } else {
      elem->init.value = parse_assignment_expression(parser);
    }
    if (!elem->init.value || parser->failed)
      return NULL;
    list_append(&elems, elem);
    token = parser_peek(parser);
    if (tok_is_punct(token, ",")) {
      parser_take(parser);
      continue;
    }
    if (tok_is_punct(token, "}")) {
      parser_take(parser);
      break;
    }
    parser_fail(parser, token, "expected ',' or '}' in initializer list");
    return NULL;
  }
  list->init.elements = elems.head;
  node_span_end(list, parser_last(parser));
  return list;
}

static Node *parse_parameter_list(Parser *parser, int *out_has_proto,
                                  int *out_variadic) {
  NodeList list = {NULL, NULL};
  if (out_has_proto)
    *out_has_proto = 0;
  if (out_variadic)
    *out_variadic = 0;
  const Token *token = parser_peek(parser);
  if (tok_is_punct(token, ")")) {
    parser_take(parser);
    if (out_has_proto)
      *out_has_proto = 0;
    return NULL;
  }
  if (tok_is_keyword(token, "void") &&
      tok_is_punct(parser_peek_next(parser), ")")) {
    parser_take(parser);
    parser_take(parser);
    if (out_has_proto)
      *out_has_proto = 1;
    return NULL;
  }
  int after_comma = 0;
  for (;;) {
    token = parser_peek(parser);
    if (!token) {
      parser_fail(parser, NULL, "expected ')'");
      return NULL;
    }
    if (tok_is_punct(token, ")")) {
      if (after_comma) {
        parser_fail(parser, token, "expected parameter declaration");
        return NULL;
      }
      parser_take(parser);
      if (out_has_proto)
        *out_has_proto = 1;
      return list.head;
    }
    if (tok_is_punct(token, "...")) {
      parser_take(parser);
      if (out_variadic)
        *out_variadic = 1;
      if (!tok_is_punct(parser_peek(parser), ")")) {
        parser_fail(parser, parser_peek(parser), "expected ')'");
        return NULL;
      }
      parser_take(parser);
      if (out_has_proto)
        *out_has_proto = 1;
      return list.head;
    }
    Type *base = NULL;
    const Token *spec = parse_decl_spec(parser, &base, NULL, NULL, 1);
    if (!spec) {
      if (!parser->failed)
        parser_fail(parser, token, "expected parameter declaration");
      return NULL;
    }
    parser_skip_attributes(parser);
    ParsedDecl decl;
    if (parse_declarator(parser, base, 1, &decl) != 0)
      return NULL;
    parser_skip_attributes(parser);
    Type *ptype = decl.type;
    if (ptype && (ptype->kind & TYPE_ARRAY))
      ptype = parser_type_ptrto(parser, ptype->ty_array.atype);
    else if (ptype && (ptype->kind & TYPE_FUNCTION))
      ptype = parser_type_ptrto(parser, ptype);
    if (!ptype || ptype == pred_void) {
      const Token *next = parser_peek(parser);
      /* A syntactically complete void parameter (`void,` / `void)`) is
         unsupported; anything else means the ')' itself is missing. */
      if (ptype == pred_void && !tok_is_punct(next, ",") &&
          !tok_is_punct(next, ")")) {
        parser_fail(parser, next, "expected ')'");
      } else {
        parser_fail(parser, spec,
                    "unsupported parameter type 'void' in parameter list "
                    "(unsupported is not invalid C)");
      }
      return NULL;
    }
    Node *node = parser_node(parser, NODE_OBJECT, spec);
    node->decl.name = decl.name;
    node->type = ptype;
    list_append(&list, node);
    token = parser_peek(parser);
    if (tok_is_punct(token, ",")) {
      parser_take(parser);
      after_comma = 1;
      continue;
    }
    if (tok_is_punct(token, ")")) {
      parser_take(parser);
      node_span_end(node, parser_last(parser));
      if (out_has_proto)
        *out_has_proto = 1;
      return list.head;
    }
    parser_fail(parser, token, "expected ',' or ')'");
    return NULL;
  }
}

static void free_decl_type(Type *type) {
  if (!type)
    return;
  if (type->kind & TYPE_FUNCTION) {
    for (int i = 0; i < type->param_count; i++)
      free_decl_type(type->param_types[i]);
    free_decl_type(type->ty_func.rtype);
  } else if (type->kind & TYPE_POINTER) {
    free_decl_type(type->ty_ptr);
  } else if (type->kind & TYPE_ARRAY) {
    free_decl_type(type->ty_array.atype);
  } else {
    return;
  }
  type_free(type);
}

static void parser_note_binding(Parser *parser, const Token *name, Type *type,
                                int is_function) {
  Symbol *existing;
  Symbol *sym;
  if (!parser || !parser->tabref || !name || !name->spelling || !type)
    return;
  existing = scope_lookup_local(parser->tabref->current, (Token *)name);
  if (existing) {
    if (!existing->is_enum_const) {
      existing->type = type;
      existing->kind = is_function ? SYMBOL_FUNCTION : SYMBOL_OBJECT;
    }
    return;
  }
  sym = symbol_create(STORE_AUTO, type, (Token *)name);
  if (!sym)
    return;
  sym->kind = is_function ? SYMBOL_FUNCTION : SYMBOL_OBJECT;
  if (symtab_install(parser->tabref, sym) < 0)
    symbol_destroy(sym);
}

static int parse_declaration(Parser *parser, const Token *spec, Type *spec_type,
                             const Token *storage_tok, int thread_local,
                             int external, NodeList *out) {
  int storage = 0;
  if (storage_tok && storage_tok->spelling) {
    if (!strcmp(storage_tok->spelling, "static"))
      storage = 1;
    else if (!strcmp(storage_tok->spelling, "extern"))
      storage = 2;
    else if (!strcmp(storage_tok->spelling, "typedef"))
      storage = 3;
    else if (!strcmp(storage_tok->spelling, "inline"))
      storage = 1;
  }
  int first_declarator = 1;
  if ((spec_type->kind & (TYPE_STRUCT | TYPE_UNION | TYPE_ENUM)) &&
      tok_is_punct(parser_peek(parser), ";")) {
    Node *decl_node = parser_node(parser, NODE_OBJECT, spec);
    if (!decl_node)
      return -1;
    parser_take(parser);
    decl_node->decl.name = NULL;
    decl_node->type = spec_type;
    decl_node->storage_class = 3 | (thread_local ? 4 : 0);
    node_span_end(decl_node, parser_last(parser));
    list_append(out, decl_node);
    return 0;
  }
  for (;;) {
    ParsedDecl decl;
    parser_skip_attributes(parser);
    if (parse_declarator(parser, spec_type, 0, &decl) != 0)
      return -1;
    parser_skip_attributes(parser);
    const Token *token = parser_peek(parser);
    if (storage == 3) {
      if (!decl.name) {
        parser_fail(parser, token, "expected identifier");
        return -1;
      }
      if (!scope_typedef_install(parser->tabref->current, decl.name->spelling,
                                 decl.type)) {
        /* duplicate typedef is tolerated only when identical; still keep one */
      }
      Node *node = parser_node(parser, NODE_OBJECT, spec);
      node->decl.name = decl.name;
      node->type = decl.type;
      node->storage_class = 3 | (thread_local ? 4 : 0);
      list_append(out, node);
    } else if (decl.is_function) {
      token = parser_peek(parser);
      if (external && token && tok_is_punct(token, "{")) {
        if (!first_declarator) {
          parser_fail(parser, token,
                      "function definition after ',' in a declaration");
          return -1;
        }
        for (Node *p = decl.params; p; p = p->next) {
          if (!p->decl.name) {
            if (p->origin)
              qcc_error_source(p->origin, p->line, p->column,
                               "parameter name omitted");
            else
              parser_fail(parser, spec, "parameter name omitted");
            parser->failed = 1;
            return -1;
          }
        }
        symtab_enter(parser->tabref);
        for (Node *p = decl.params; p; p = p->next)
          if (p->decl.name && p->type)
            parser_note_binding(parser, p->decl.name, p->type, 0);
        Node *body = parse_block(parser);
        if (!body)
          return -1;
        symtab_leave(parser->tabref);
        Node *node = parser_node(parser, NODE_FUNCTION, spec);
        node->decl.name = decl.name;
        node->decl.params = decl.params;
        node->decl.body = body;
        node->type = decl.type;
        node->storage_class = storage | (thread_local ? 4 : 0);
        node_span_end(node, parser_last(parser));
        list_append(out, node);
        if (external && decl.name)
          parser_note_binding(parser, decl.name, decl.type, 1);
        return 0;
      }
      Node *node = parser_node(parser, NODE_PROTOTYPE, spec);
      node->decl.name = decl.name;
      node->decl.params = decl.params;
      node->type = decl.type;
      node->storage_class = storage | (thread_local ? 4 : 0);
      list_append(out, node);
      if (decl.name)
        parser_note_binding(parser, decl.name, decl.type, 1);
    } else {
      token = parser_peek(parser);
      Node *init = NULL;
      if (token && tok_is_punct(token, "=")) {
        parser_take(parser);
        init = tok_is_punct(parser_peek(parser), "{")
                   ? parse_initializer(parser)
                   : parse_assignment_expression(parser);
        if (!init)
          return -1;
      }
      if (init && decl.type && (decl.type->kind & TYPE_ARRAY) &&
          decl.type->ty_array.length == 0)
        decl.type = parser_infer_array_length(parser, decl.type, init);
      Node *node = parser_node(parser, NODE_OBJECT, spec);
      node->decl.name = decl.name;
      node->decl.init = init;
      node->type = decl.type;
      node->storage_class = storage | (thread_local ? 4 : 0);
      list_append(out, node);
      if (decl.name)
        parser_note_binding(parser, decl.name, decl.type, 0);
    }
    token = parser_peek(parser);
    if (token && tok_is_punct(token, ",")) {
      parser_take(parser);
      first_declarator = 0;
      continue;
    }
    if (token && tok_is_punct(token, ";")) {
      parser_take(parser);
      if (out->tail)
        node_span_end(out->tail, parser_last(parser));
      return 0;
    }
    parser_fail(parser, token, "expected ';'");
    return -1;
  }
}

/* 6.8.2: block scope, `{` is still the current token */
static Node *parse_block(Parser *parser) {
  const Token *open = parser_peek(parser);
  NodeList items = {NULL, NULL};
  Node *block;

  if (!tok_is_punct(open, "{")) {
    parser_fail(parser, open, "expected '{'");
    return NULL;
  }
  parser_take(parser);

  symtab_enter(parser->tabref);
  block = parser_node(parser, NODE_BLOCK, open);
  if (!block)
    return NULL;

  for (;;) {
    const Token *token = parser_peek(parser);
    Node *item;

    if (!token) {
      parser_fail(parser, NULL, "expected '}'");
      if (open)
        qcc_error_note_token(parser_source(parser), open,
                             "to match this '{' here");
      return NULL;
    }
    if (tok_is_punct(token, "}")) {
      parser_take(parser);
      break;
    }

    if (tok_starts_declaration(parser, token)) {
      Type *spec_type = NULL;
      const Token *storage_tok = NULL;
      int thread_local = 0;
      const Token *spec =
          parse_decl_spec(parser, &spec_type, &storage_tok, &thread_local, 0);

      if (!spec) {
        parser_fail(parser, token, "expected declaration specifier");
        return NULL;
      }
      if (parse_declaration(parser, spec, spec_type, storage_tok, thread_local,
                            0, &items) != 0)
        return NULL;
      continue;
    }

    item = parse_statement(parser);
    if (parser->failed)
      return NULL;
    list_append(&items, item);
  }

  symtab_leave(parser->tabref);
  block->c.ifnode = items.head;
  node_span_end(block, parser_last(parser));
  return block;
}

static int tok_is_asm_keyword(const Token *token) {
  if (!token || !token->spelling)
    return 0;
  return !strcmp(token->spelling, "__asm__") ||
         !strcmp(token->spelling, "__asm") || !strcmp(token->spelling, "asm");
}

static int tok_is_asm_qualifier(const Token *token) {
  if (!token || !token->spelling)
    return 0;
  return !strcmp(token->spelling, "volatile") ||
         !strcmp(token->spelling, "__volatile__") ||
         !strcmp(token->spelling, "inline") ||
         !strcmp(token->spelling, "__inline__") ||
         !strcmp(token->spelling, "goto");
}

static char *parser_asm_string(Parser *parser) {
  char *out = NULL;
  size_t len = 0, cap = 0;
  for (;;) {
    const Token *token = parser_peek(parser);
    DecodedString decoded;
    if (!token || token->cclass != TOKEN_CLASS_STRING)
      break;
    parser_take(parser);
    if (literal_decode_string(token->spelling, &decoded) != LITERAL_OK ||
        decoded.wide) {
      literal_decoded_string_free(&decoded);
      parser_fail(parser, token, "invalid inline asm string literal");
      free(out);
      return NULL;
    }
    if (len + decoded.bytes + 1 > cap) {
      size_t grow = cap ? cap * 2 : 64;
      while (grow < len + decoded.bytes + 1)
        grow *= 2;
      char *grown = realloc(out, grow);
      if (!grown) {
        literal_decoded_string_free(&decoded);
        parser_fail(parser, token, "out of memory in inline asm");
        free(out);
        return NULL;
      }
      out = grown;
      cap = grow;
    }
    memcpy(out + len, decoded.data, decoded.bytes);
    len += decoded.bytes;
    out[len] = '\0';
    literal_decoded_string_free(&decoded);
  }
  if (!out) {
    parser_fail(parser, parser_peek(parser),
                "expected string literal in inline asm");
    return NULL;
  }
  return out;
}

static int parse_asm_operands(Parser *parser, AsmOperand **out,
                              size_t *out_count) {
  AsmOperand *operands = NULL;
  size_t count = 0, cap = 0;
  const Token *token = parser_peek(parser);
  if (!token || tok_is_punct(token, ":") || tok_is_punct(token, ")")) {
    *out = NULL;
    *out_count = 0;
    return 0;
  }
  for (;;) {
    char *name = NULL;
    char *constraint;
    Node *expr;
    if (tok_is_punct(parser_peek(parser), "[")) {
      const Token *n;
      parser_take(parser);
      n = parser_peek(parser);
      if (!tok_is_ident(n)) {
        parser_fail(parser, n, "expected asm operand name");
        goto fail;
      }
      parser_take(parser);
      name = strdup(n->spelling ? n->spelling : "");
      if (!name) {
        parser_fail(parser, n, "out of memory in inline asm");
        goto fail;
      }
      if (!parser_expect_punct(parser, "]", "expected ']' after asm name"))
        goto fail;
    }
    constraint = parser_asm_string(parser);
    if (!constraint || parser->failed)
      goto fail;
    if (!parser_expect_punct(parser, "(", "expected '(' after asm constraint")) {
      free(constraint);
      goto fail;
    }
    expr = parse_expression(parser);
    if (!expr || parser->failed) {
      free(constraint);
      goto fail;
    }
    if (!parser_expect_punct(parser, ")", "expected ')' after asm operand")) {
      free(constraint);
      goto fail;
    }
    if (count == cap) {
      size_t grow = cap ? cap * 2 : 4;
      AsmOperand *grown = realloc(operands, grow * sizeof *grown);
      if (!grown) {
        free(constraint);
        parser_fail(parser, token, "out of memory in inline asm");
        goto fail;
      }
      operands = grown;
      cap = grow;
    }
    operands[count].name = name;
    operands[count].constraint = constraint;
    operands[count].expr = expr;
    count++;
    token = parser_peek(parser);
    if (tok_is_punct(token, ",")) {
      parser_take(parser);
      continue;
    }
    break;
  }
  *out = operands;
  *out_count = count;
  return 0;
fail:
  for (size_t k = 0; k < count; k++) {
    free(operands[k].name);
    free(operands[k].constraint);
  }
  free(operands);
  return -1;
}

static Node *parse_asm_statement(Parser *parser) {
  const Token *start = parser_take(parser);
  AsmStmt *stmt = calloc(1, sizeof *stmt);
  Node *node;
  if (!stmt) {
    parser_fail(parser, start, "out of memory in inline asm");
    return NULL;
  }
  while (tok_is_asm_qualifier(parser_peek(parser))) {
    const Token *q = parser_take(parser);
    if (q && q->spelling &&
        (!strcmp(q->spelling, "volatile") ||
         !strcmp(q->spelling, "__volatile__")))
      stmt->is_volatile = 1;
  }
  if (!parser_expect_punct(parser, "(", "expected '(' after asm"))
    goto fail;
  stmt->tmpl = parser_asm_string(parser);
  if (!stmt->tmpl || parser->failed)
    goto fail;
  if (tok_is_punct(parser_peek(parser), ":")) {
    parser_take(parser);
    if (parse_asm_operands(parser, &stmt->outputs, &stmt->noutputs) != 0)
      goto fail;
    if (tok_is_punct(parser_peek(parser), ":")) {
      parser_take(parser);
      if (parse_asm_operands(parser, &stmt->inputs, &stmt->ninputs) != 0)
        goto fail;
      if (tok_is_punct(parser_peek(parser), ":")) {
        parser_take(parser);
        if (!tok_is_punct(parser_peek(parser), ":") &&
            !tok_is_punct(parser_peek(parser), ")")) {
          for (;;) {
            char *clobber;
            if (tok_is_punct(parser_peek(parser), "[")) {
              const Token *n;
              parser_take(parser);
              n = parser_peek(parser);
              if (!tok_is_ident(n)) {
                parser_fail(parser, n, "expected clobber name");
                goto fail;
              }
              parser_take(parser);
              if (!parser_expect_punct(parser, "]",
                                       "expected ']' after clobber name"))
                goto fail;
            }
            clobber = parser_asm_string(parser);
            if (!clobber || parser->failed) {
              free(clobber);
              goto fail;
            }
            char **grown = realloc(stmt->clobbers,
                                   (stmt->nclobbers + 1) * sizeof *grown);
            if (!grown) {
              free(clobber);
              parser_fail(parser, start, "out of memory in inline asm");
              goto fail;
            }
            stmt->clobbers = grown;
            stmt->clobbers[stmt->nclobbers++] = clobber;
            if (!tok_is_punct(parser_peek(parser), ","))
              break;
            parser_take(parser);
          }
        }
        if (tok_is_punct(parser_peek(parser), ":")) {
          parser_take(parser);
          int depth = 0;
          while (parser_peek(parser)) {
            const Token *t = parser_peek(parser);
            if (depth == 0 && tok_is_punct(t, ")"))
              break;
            if (tok_is_punct(t, "("))
              depth++;
            else if (tok_is_punct(t, ")"))
              depth--;
            parser_take(parser);
          }
        }
      }
    }
  }
  if (!parser_expect_punct(parser, ")", "expected ')' after asm statement"))
    goto fail;
  if (!parser_expect_punct(parser, ";", "expected ';' after asm statement"))
    goto fail;
  node = parser_node(parser, NODE_ASM, start);
  if (!node)
    goto fail;
  node->asmstmt = stmt;
  return node;
fail:
  free(stmt->tmpl);
  for (size_t k = 0; k < stmt->noutputs; k++) {
    free(stmt->outputs[k].name);
    free(stmt->outputs[k].constraint);
  }
  free(stmt->outputs);
  for (size_t k = 0; k < stmt->ninputs; k++) {
    free(stmt->inputs[k].name);
    free(stmt->inputs[k].constraint);
  }
  free(stmt->inputs);
  for (size_t k = 0; k < stmt->nclobbers; k++)
    free(stmt->clobbers[k]);
  free(stmt->clobbers);
  free(stmt);
  return NULL;
}

static Node *parse_statement(Parser *parser) {
  const Token *token = parser_peek(parser);
  const Token *keyword;
  Node *node;

  if (!token) {
    parser_fail(parser, NULL, "expected statement");
    return NULL;
  }

  if (tok_is_punct(token, "{"))
    return parse_block(parser);

  /* null statement: carries no scope and no items */
  if (tok_is_punct(token, ";")) {
    parser_take(parser);
    return parser_node(parser, NODE_NULL, token);
  }

  if (tok_is_asm_keyword(token))
    return parse_asm_statement(parser);

  if (tok_is_keyword(token, "if")) {
    Node *cond;
    Node *then_statement;
    Node *else_statement = NULL;

    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;
    cond = parse_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    then_statement = parse_statement(parser);
    if (parser->failed)
      return NULL;

    token = parser_peek(parser);
    if (tok_is_keyword(token, "else")) {
      parser_take(parser);
      else_statement = parse_statement(parser);
      if (parser->failed)
        return NULL;
    }

    node = parser_node(parser, NODE_IF, keyword);
    if (!node)
      return NULL;
    node->c.cond = cond;
    node->c.ifnode = then_statement;
    node->c.elnode = else_statement;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "while")) {
    Node *cond;
    Node *body;

    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;
    cond = parse_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_WHILE, keyword);
    if (!node)
      return NULL;
    node->c.cond = cond;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "do")) {
    Node *body;
    Node *cond;

    keyword = parser_take(parser);
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_keyword(parser, "while", "expected 'while'"))
      return NULL;
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;
    cond = parse_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;

    node = parser_node(parser, NODE_DO, keyword);
    if (!node)
      return NULL;
    node->c.cond = cond;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "for")) {
    Node *init = NULL;
    Node *cond = NULL;
    Node *step = NULL;
    Node *body;

    keyword = parser_take(parser);
    symtab_enter(parser->tabref);
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;

    token = parser_peek(parser);
    if (tok_is_punct(token, ";")) {
      parser_take(parser);
    } else if (tok_starts_declaration(parser, token)) {
      NodeList declarations = {NULL, NULL};
      Type *spec_type = NULL;
      const Token *storage_tok = NULL;
      int thread_local = 0;
      const Token *spec =
          parse_decl_spec(parser, &spec_type, &storage_tok, &thread_local, 0);

      if (!spec) {
        parser_fail(parser, token, "expected declaration specifier");
        return NULL;
      }
      /* 6.8.5p3: a `for` loop declaration is an implicit block declaration;
         only `auto` storage is allowed there */
      if (storage_tok || thread_local) {
        parser_fail(parser, storage_tok ? storage_tok : parser_last(parser),
                    "storage class specified in 'for' loop declaration");
        return NULL;
      }
      if (parse_declaration(parser, spec, spec_type, storage_tok, thread_local,
                            0, &declarations) != 0)
        return NULL;
      init = declarations.head;
    } else {
      init = parse_expression(parser);
      if (parser->failed)
        return NULL;
      if (!parser_expect_punct(parser, ";", "expected ';'"))
        return NULL;
    }

    token = parser_peek(parser);
    if (!tok_is_punct(token, ";")) {
      cond = parse_expression(parser);
      if (parser->failed)
        return NULL;
    }
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;

    token = parser_peek(parser);
    if (!tok_is_punct(token, ")")) {
      step = parse_expression(parser);
      if (parser->failed)
        return NULL;
    }
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;

    body = parse_statement(parser);
    if (parser->failed)
      return NULL;
    symtab_leave(parser->tabref);

    node = parser_node(parser, NODE_FOR, keyword);
    if (!node)
      return NULL;
    node->loop.init = init;
    node->loop.cond = cond;
    node->loop.step = step;
    node->loop.body = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "switch")) {
    Node *cond;
    Node *body;

    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;
    cond = parse_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_SWITCH, keyword);
    if (!node)
      return NULL;
    node->c.cond = cond;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "case")) {
    Node *value;
    Node *body;

    keyword = parser_take(parser);
    value = parse_conditional_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ":", "expected ':'"))
      return NULL;
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_CASE, keyword);
    if (!node)
      return NULL;
    node->c.cond = value;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "default")) {
    Node *body;

    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, ":", "expected ':'"))
      return NULL;
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_DEFAULT, keyword);
    if (!node)
      return NULL;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "break")) {
    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;
    return parser_node(parser, NODE_BREAK, keyword);
  }

  if (tok_is_keyword(token, "continue")) {
    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;
    return parser_node(parser, NODE_CONTINUE, keyword);
  }

  if (tok_is_keyword(token, "return")) {
    Node *value = NULL;

    keyword = parser_take(parser);
    token = parser_peek(parser);
    if (!tok_is_punct(token, ";")) {
      value = parse_expression(parser);
      if (parser->failed)
        return NULL;
    }
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;

    node = parser_node(parser, NODE_RETURN, keyword);
    if (!node)
      return NULL;
    node->c.cond = value;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "goto")) {
    const Token *name;

    keyword = parser_take(parser);
    name = parser_peek(parser);
    if (!tok_is_ident(name)) {
      parser_fail(parser, name, "expected identifier");
      return NULL;
    }
    parser_take(parser);
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;

    node = parser_node(parser, NODE_GOTO, keyword);
    if (!node)
      return NULL;
    node->label = name;
    node_span_end(node, parser_last(parser));
    return node;
  }

  /* labeled statement: an identifier followed by ':' */
  if (tok_is_ident(token) && tok_is_punct(parser_peek_next(parser), ":")) {
    const Token *name = parser_take(parser);
    Node *body;

    parser_take(parser);
    body = parse_statement(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_LABEL, name);
    if (!node)
      return NULL;
    node->label = name;
    node->c.ifnode = body;
    node_span_end(node, parser_last(parser));
    return node;
  }

  /* expression statement */
  {
    Node *value = parse_expression(parser);

    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ";", "expected ';'"))
      return NULL;

    node = parser_node(parser, NODE_EXPR, token);
    if (!node)
      return NULL;
    node->c.cond = value;
    node_span_end(node, parser_last(parser));
    return node;
  }
}

static int parser_field_offset(Type *comp, const char *member,
                               int *offset_out) {
  Field *f;
  if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION)) || !member)
    return -1;
  for (f = comp->ty_comp.fields; f; f = f->next) {
    if (f->name && f->name->spelling &&
        strcmp(f->name->spelling, member) == 0) {
      *offset_out += f->offset;
      return 0;
    }
    if (!f->name && f->type && (f->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
      int nested = 0;
      if (parser_field_offset(f->type, member, &nested) == 0) {
        *offset_out += f->offset + nested;
        return 0;
      }
    }
  }
  return -1;
}

static Node *parse_primary_expression(Parser *parser) {
  const Token *token = parser_peek(parser);
  const Token *taken;
  Node *node;

  if (!token) {
    parser_fail(parser, NULL, "expected expression");
    return NULL;
  }

  if (tok_is_punct(token, "(")) {
    Node *inner;

    parser_take(parser);
    inner = parse_expression(parser);
    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    return inner;
  }

  if (tok_is_ident(token)) {
    taken = parser_take(parser);
    node = parser_node(parser, NODE_IDENT, taken);
    if (!node)
      return NULL;
    node->ident.name = taken;
    return node;
  }

  if (token->cclass == TOKEN_CLASS_NUMBER ||
      token->cclass == TOKEN_CLASS_CHAR) {
    taken = parser_take(parser);
    node = parser_node(parser, NODE_CONST, taken);
    if (!node)
      return NULL;
    node->v.value = taken;
    return node;
  }

  if (token->cclass == TOKEN_CLASS_STRING) {
    taken = parser_take(parser);
    node = parser_node(parser, NODE_STRING, taken);
    if (!node)
      return NULL;
    node->v.value = taken;
    return node;
  }

  parser_fail(parser, token, "expected expression");
  return NULL;
}

static Node *parse_postfix_expression(Parser *parser) {
  Node *expression = parse_primary_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token *token = parser_peek(parser);
    const Token *taken;
    Node *node;

    if (!token)
      break;

    if (tok_is_punct(token, "(")) {
      NodeList arguments = {NULL, NULL};

      taken = parser_take(parser);
      if (expression && expression->kind == NODE_IDENT &&
          expression->ident.name && expression->ident.name->spelling &&
          strcmp(expression->ident.name->spelling, "__builtin_offsetof") == 0) {
        Type *agg = NULL;
        const Token *member;
        int offset = 0;
        const Token *spec = parse_decl_spec(parser, &agg, NULL, NULL, 0);
        if (!spec) {
          if (!parser->failed)
            parser_fail(parser, parser_peek(parser),
                        "expected type name in offsetof");
          return NULL;
        }
        if (!parser_expect_punct(parser, ",", "expected ',' in offsetof"))
          return NULL;
        member = parser_peek(parser);
        if (!tok_is_ident(member)) {
          parser_fail(parser, member, "expected member name in offsetof");
          return NULL;
        }
        parser_take(parser);
        if (parser_field_offset(agg, member->spelling, &offset) != 0) {
          parser_fail(parser, member, "no member named '%s' in offsetof",
                      member->spelling);
          return NULL;
        }
        if (!parser_expect_punct(parser, ")", "expected ')' in offsetof"))
          return NULL;
        node = parser_node(parser, NODE_SIZEOF, taken);
        if (!node)
          return NULL;
        node->e.op = taken;
        node->sem_op = "offsetof";
        node->operand_type = pred_ulong;
        node->binding_id = offset;
        node_span_end(node, parser_last(parser));
        expression = node;
        continue;
      }
      if (expression && expression->kind == NODE_IDENT &&
          expression->ident.name && expression->ident.name->spelling &&
          strcmp(expression->ident.name->spelling, "__builtin_va_arg") == 0) {
        Node *argument = parse_assignment_expression(parser);
        Type *vtype = NULL;
        ParsedDecl decl;
        const Token *spec;
        if (parser->failed)
          return NULL;
        if (!parser_expect_punct(parser, ",",
                                 "expected ',' before va_arg type"))
          return NULL;
        spec = parse_decl_spec(parser, &vtype, NULL, NULL, 0);
        if (!spec) {
          if (!parser->failed)
            parser_fail(parser, parser_peek(parser),
                        "expected type name in va_arg");
          return NULL;
        }
        if (parse_declarator(parser, vtype, 1, &decl) != 0)
          return NULL;
        if (decl.name) {
          parser_fail(parser, decl.name, "expected ')'");
          return NULL;
        }
        if (!parser_expect_punct(parser, ")", "expected ')'"))
          return NULL;
        node = parser_node(parser, NODE_CALL, taken);
        if (!node)
          return NULL;
        node->f.name = expression;
        node->f.args = argument;
        node->operand_type = decl.type;
        node_span_end(node, parser_last(parser));
        expression = node;
        continue;
      }
      if (!tok_is_punct(parser_peek(parser), ")")) {
        for (;;) {
          Node *argument = parse_assignment_expression(parser);

          if (parser->failed)
            return NULL;
          list_append(&arguments, argument);

          token = parser_peek(parser);
          if (tok_is_punct(token, ",")) {
            parser_take(parser);
            continue;
          }
          break;
        }
      }
      if (!parser_expect_punct(parser, ")", "expected ')'"))
        return NULL;

      node = parser_node(parser, NODE_CALL, taken);
      if (!node)
        return NULL;
      node->f.name = expression;
      node->f.args = arguments.head;
      node_span_end(node, parser_last(parser));
      expression = node;
      continue;
    }

    if (tok_is_punct(token, "[")) {
      Node *index;

      taken = parser_take(parser);
      index = parse_expression(parser);
      if (parser->failed)
        return NULL;
      if (!parser_expect_punct(parser, "]", "expected ']'"))
        return NULL;

      node = parser_node(parser, NODE_SUBSCRIPT, taken);
      if (!node)
        return NULL;
      node->e.op = taken;
      node->e.lhs = expression;
      node->e.rhs = index;
      node_span_end(node, parser_last(parser));
      expression = node;
      continue;
    }

    if (tok_is_punct(token, ".") || tok_is_punct(token, "->")) {
      const Token *member;

      taken = parser_take(parser);
      member = parser_peek(parser);
      if (!tok_is_ident(member)) {
        parser_fail(parser, member, "expected identifier");
        return NULL;
      }
      parser_take(parser);

      node = parser_node(parser, NODE_ACCESS, taken);
      if (!node)
        return NULL;
      node->access.op = taken;
      node->access.object = expression;
      node->access.member = member;
      node_span_end(node, parser_last(parser));
      expression = node;
      continue;
    }

    if (tok_is_punct(token, "++") || tok_is_punct(token, "--")) {
      taken = parser_take(parser);

      node = parser_node(parser, NODE_POSTFIX, taken);
      if (!node)
        return NULL;
      node->e.op = taken;
      node->e.lhs = expression;
      node_span_end(node, parser_last(parser));
      expression = node;
      continue;
    }

    break;
  }

  return expression;
}

static Node *parse_unary_expression(Parser *parser) {
  const Token *token = parser_peek(parser);
  const Token *taken;
  Node *operand;
  Node *node;

  if (!token) {
    parser_fail(parser, NULL, "expected expression");
    return NULL;
  }

  if (tok_is_punct(token, "(") &&
      tok_starts_declaration(parser, parser_peek_next(parser))) {
    Type *type = NULL;

    taken = parser_take(parser);
    if (!parse_decl_spec(parser, &type, NULL, NULL, 0))
      return NULL;
    {
      ParsedDecl decl;
      if (parse_declarator(parser, type, 1, &decl) != 0)
        return NULL;
      type = decl.type;
      if (decl.name) {
        parser_fail(parser, decl.name, "expected ')'");
        return NULL;
      }
    }
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
    if (tok_is_punct(parser_peek(parser), "{")) {
      Node *init = parse_initializer(parser);
      if (!init)
        return NULL;
      init->type = parser_infer_array_length(parser, type, init);
      return init;
    }
    operand = parse_unary_expression(parser);
    if (parser->failed)
      return NULL;
    node = parser_node(parser, NODE_TYPECAST, taken);
    if (!node)
      return NULL;
    node->e.op = taken;
    node->type = type;
    node->e.lhs = operand;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_matches(token, unary_operators)) {
    taken = parser_take(parser);
    operand = parse_unary_expression(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_UNARY, taken);
    if (!node)
      return NULL;
    node->e.op = taken;
    node->e.lhs = operand;
    node_span_end(node, parser_last(parser));
    return node;
  }

  if (tok_is_keyword(token, "sizeof")) {
    Type *type = NULL;

    taken = parser_take(parser);
    node = parser_node(parser, NODE_SIZEOF, taken);
    if (!node)
      return NULL;
    node->e.op = taken;

    /* 6.5.3: `sizeof (type-name)` when the paren opens a declaration,
       otherwise a unary expression follows (6.5.3p2); the abstract
       declarator of a type-name is only ever a `*` chain */
    if (tok_is_punct(parser_peek(parser), "(") &&
        tok_starts_declaration(parser, parser_peek_next(parser))) {
      parser_take(parser);
      if (!parse_decl_spec(parser, &type, NULL, NULL, 0))
        return NULL;

      {
        ParsedDecl decl;
        if (parse_declarator(parser, type, 1, &decl) != 0)
          return NULL;
        type = decl.type;
        if (decl.name) {
          parser_fail(parser, decl.name, "expected ')'");
          return NULL;
        }
      }
      if (!parser_expect_punct(parser, ")", "expected ')'"))
        return NULL;
      node->operand_type = type;
      node_span_end(node, parser_last(parser));
      return node;
    }

    if (tok_is_keyword(parser_peek(parser), "sizeof")) {
      parser_fail(parser, parser_peek(parser),
                  "unsupported sizeof operand: nested 'sizeof'");
      return NULL;
    }

    operand = parse_unary_expression(parser);
    if (parser->failed)
      return NULL;
    node->e.lhs = operand;
    node_span_end(node, parser_last(parser));
    return node;
  }

  return parse_postfix_expression(parser);
}

static Node *parse_binary_expression(Parser *parser, int min_precedence) {
  Node *lhs = parse_unary_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token *token = parser_peek(parser);
    int precedence = binary_precedence(token);
    Node *rhs;
    Node *node;

    if (precedence == 0 || precedence < min_precedence)
      break;

    parser_take(parser);
    rhs = parse_binary_expression(parser, precedence + 1);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_BINARY, token);
    if (!node)
      return NULL;
    node->e.op = token;
    node->e.lhs = lhs;
    node->e.rhs = rhs;
    node_span_end(node, parser_last(parser));
    lhs = node;
  }

  return lhs;
}

static Node *parse_conditional_expression(Parser *parser) {
  Node *condition = parse_binary_expression(parser, 1);
  const Token *token;
  Node *node;

  if (parser->failed)
    return NULL;

  token = parser_peek(parser);
  if (!tok_is_punct(token, "?"))
    return condition;

  parser_take(parser);
  {
    Node *then_expression = parse_expression(parser);
    Node *else_expression;

    if (parser->failed)
      return NULL;
    if (!parser_expect_punct(parser, ":", "expected ':'"))
      return NULL;
    else_expression = parse_conditional_expression(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_TERNARY, token);
    if (!node)
      return NULL;
    node->c.cond = condition;
    node->c.ifnode = then_expression;
    node->c.elnode = else_expression;
    node_span_end(node, parser_last(parser));
    return node;
  }
}

static Node *parse_assignment_expression(Parser *parser) {
  Node *lhs = parse_conditional_expression(parser);
  const Token *token;
  const Token *op;
  Node *rhs;
  Node *node;

  if (parser->failed)
    return NULL;

  token = parser_peek(parser);
  if (!tok_matches(token, assignment_operators))
    return lhs;

  op = parser_take(parser);
  rhs = parse_assignment_expression(parser);
  if (parser->failed)
    return NULL;

  node = parser_node(parser, NODE_ASSIGN, op);
  if (!node)
    return NULL;
  node->e.op = op;
  node->e.lhs = lhs;
  node->e.rhs = rhs;
  node_span_end(node, parser_last(parser));
  return node;
}

static Node *parse_expression(Parser *parser) {
  Node *lhs = parse_assignment_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token *token = parser_peek(parser);
    Node *rhs;
    Node *node;

    if (!tok_is_punct(token, ","))
      break;

    parser_take(parser);
    rhs = parse_assignment_expression(parser);
    if (parser->failed)
      return NULL;

    node = parser_node(parser, NODE_BINARY, token);
    if (!node)
      return NULL;
    node->e.op = token;
    node->e.lhs = lhs;
    node->e.rhs = rhs;
    node_span_end(node, parser_last(parser));
    lhs = node;
  }

  return lhs;
}

/* ------------------------------------------------------------------ */
/* api                                                                 */
/* ------------------------------------------------------------------ */

Parser *parser_create(Lexer *lexer, Symtab *tabref) {
  Parser *parser = (Parser *)calloc(1, sizeof(Parser));

  if (!parser)
    return NULL;

  parser->lexer = lexer;
  parser->tabref = tabref;
  return parser;
}

void parser_destroy(Parser *parser) {
  if (!parser)
    return;

  parser_release_nodes(parser);
  parser_release_types(parser);
  free(parser->nodes);
  parser->nodes = NULL;
  parser->node_capacity = 0;
  free(parser);
  return;
}

Node *parser_run(Parser *parser) {
  NodeList items = {NULL, NULL};
  const Token *start;
  Node *unit;

  if (!parser || !parser->lexer)
    return NULL;

  /* a previous run's tree is released here, exactly once; its types stay
     tracked until parser_destroy because the shared symtab may still refer
     to them during this run */
  parser_release_nodes(parser);
  parser->index = 0;
  parser->failed = 0;

  start = parser_peek(parser);
  unit = parser_node(parser, NODE_TRANSLATION_UNIT, start);
  if (!unit)
    return NULL;

  for (;;) {
    const Token *token = parser_peek(parser);
    const Token *spec;
    const Token *storage_tok = NULL;
    int thread_local = 0;
    Type *spec_type = NULL;
    size_t before;

    /* end of the translation unit */
    if (!token)
      break;

    if (tok_is_punct(token, ";")) {
      parser_take(parser);
      continue;
    }

    if (!tok_starts_declaration(parser, token)) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }

    before = parser->index;
    spec = parse_decl_spec(parser, &spec_type, &storage_tok, &thread_local, 0);
    if (!spec) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }

    if (parse_declaration(parser, spec, spec_type, storage_tok, thread_local, 1,
                          &items) != 0)
      return NULL;

    /* every external declaration must consume at least one token */
    if (parser->index == before) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }
  }

  /* an empty translation unit is not a translation unit */
  unit->decl.body = items.head;
  node_span_end(unit, parser_last(parser));
  return unit;
}
