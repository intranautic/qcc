#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/parser.h"
#include "qcc/error.h"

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
  Node* head;
  Node* tail;
} NodeList;

static void list_append(NodeList* list, Node* node) {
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

static Source* parser_source(Parser* parser) {
  return (parser && parser->lexer) ? parser->lexer->pp_source : NULL;
}

static void parser_fail(Parser* parser, const Token* token,
                        const char* fmt, ...) {
  char message[256];
  va_list args;
  Source* source = parser_source(parser);

  /* the first diagnostic of a run is the one that matters */
  if (parser->failed)
    return;

  va_start(args, fmt);
  vsnprintf(message, sizeof message, fmt, args);
  va_end(args);

  if (token) {
    qcc_error_token(source, token, "%s", message);
  } else {
    /* an EOF diagnostic reports the file of the last real token: a
       truncated header ends there, not in its includer */
    Lexer* lexer = parser->lexer;
    const Token* last = NULL;
    for (size_t k = lexer->pp_count; k > 0; --k) {
      const Token* candidate = lexer->pp_tokens[k - 1];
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
/* token cursor                                                        */
/* ------------------------------------------------------------------ */

static void parser_sync(Parser* parser) {
  Lexer* lexer = parser->lexer;

  while (parser->index < lexer->pp_count &&
         lexer->pp_tokens[parser->index]->kind == TOKEN_PP_NEWLINE)
    parser->index++;
  return;
}

static const Token* parser_peek(Parser* parser) {
  parser_sync(parser);
  if (parser->index >= parser->lexer->pp_count)
    return NULL;
  return parser->lexer->pp_tokens[parser->index];
}

static const Token* parser_peek_next(Parser* parser) {
  size_t saved = parser->index;
  const Token* token;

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

static const Token* parser_take(Parser* parser) {
  const Token* token = parser_peek(parser);

  if (token)
    parser->index++;
  return token;
}

/* last consumed token, newline tokens are ignored */
static const Token* parser_last(Parser* parser) {
  Lexer* lexer = parser->lexer;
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

static int tok_is_punct(const Token* token, const char* text) {
  return token && token->cclass == TOKEN_CLASS_PUNCT && token->spelling &&
         strcmp(token->spelling, text) == 0;
}

static int tok_is_keyword(const Token* token, const char* text) {
  return token && token->is_keyword && token->spelling &&
         strcmp(token->spelling, text) == 0;
}

/* an identifier that is not a keyword; identifiers are never assumed to be
   type names, so this is the only spelling a declarator name may have */
static int tok_is_ident(const Token* token) {
  return token && token->cclass == TOKEN_CLASS_IDENT && !token->is_keyword;
}

static int tok_matches(const Token* token, const char* const* table) {
  int i;

  if (!token || token->cclass != TOKEN_CLASS_PUNCT || !token->spelling)
    return 0;
  for (i = 0; table[i]; i++)
    if (strcmp(token->spelling, table[i]) == 0)
      return 1;
  return 0;
}

static const char* const decl_specifiers[] = {
  "void", "char", "short", "int", "long", "float", "double",
  "signed", "unsigned", "_Bool", NULL
};

/* storage classes, function specifiers and qualifiers start declarations
   too; the specifier reader diagnoses the ones outside this slice */
static const char* const declaration_leads[] = {
  "static", "extern", "register", "inline", "typedef",
  "const", "volatile", "restrict", NULL
};

static const char* const type_qualifiers[] = {
  "const", "volatile", "restrict", NULL
};

static const char* const assignment_operators[] = {
  "=", "*=", "/=", "%=", "+=", "-=", "<<=", ">>=", "&=", "^=", "|=", NULL
};

static const char* const unary_operators[] = {
  "+", "-", "!", "~", "*", "&", "++", "--", NULL
};

/* keyword-table test shared by the declaration routers and the
   declarator readers */
static int tok_in_keywords(const Token* token, const char* const* table) {
  int i;

  if (!token || !token->is_keyword || !token->spelling)
    return 0;
  for (i = 0; table[i]; i++)
    if (strcmp(token->spelling, table[i]) == 0)
      return 1;
  return 0;
}

static int tok_starts_declaration(const Token* token) {
  return tok_in_keywords(token, decl_specifiers) ||
         tok_in_keywords(token, declaration_leads);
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
static const Token* parse_decl_spec(Parser* parser, Type** out_type,
                                    const Token** out_storage, int in_params) {
  /* specifiers each keyword never combines with, indexed like
     decl_specifiers[]; `long`-`double` is allowed separately */
  static const unsigned never[] = {
    0x3FEu, /* void:     any other specifier */
    0x27Du, /* char:     void short int long float double _Bool */
    0x273u, /* short:    void char long float double _Bool */
    0x263u, /* int:      void char float double _Bool */
    0x227u, /* long:     void char short float _Bool */
    0x3DFu, /* float:    any other specifier */
    0x38Fu, /* double:   void char short int _Bool signed unsigned */
    0x261u, /* signed:   void float double _Bool */
    0x261u, /* unsigned: void float double _Bool */
    0x1FFu  /* _Bool:    any other specifier */
  };
  const Token* first = NULL;
  const Token* storage_tok = NULL;
  unsigned seen = 0;
  int storage = 0;
  int longs = 0;
  int i;

  for (;;) {
    const Token* token = parser_peek(parser);
    unsigned bit;

    if (!token || !token->is_keyword || !token->spelling)
      break;

    /* 6.7.1: storage-class specifiers take part in the sequence; the
       token is recorded so the declaration can carry it on the node */
    if (strcmp(token->spelling, "static") == 0 ||
        strcmp(token->spelling, "extern") == 0) {
      if (in_params) {
        parser_fail(parser, token, "storage class specified for parameter");
        return NULL;
      }
      if (storage) {
        parser_fail(parser, token,
                    "multiple storage classes in declaration specifiers");
        return NULL;
      }
      storage = strcmp(token->spelling, "static") == 0 ? 1 : 2;
      storage_tok = token;
      parser_take(parser);
      if (!first)
        first = token;
      continue;
    }

    if (strcmp(token->spelling, "register") == 0) {
      parser_fail(parser, token, in_params
                    ? "storage class specified for parameter"
                    : "unsupported declarator: storage class 'register'");
      return NULL;
    }

    if (strcmp(token->spelling, "typedef") == 0) {
      parser_fail(parser, token, "unsupported declarator: 'typedef'");
      return NULL;
    }

    if (strcmp(token->spelling, "inline") == 0) {
      parser_fail(parser, token,
                  "unsupported declarator: function specifier 'inline'");
      return NULL;
    }

    if (tok_in_keywords(token, type_qualifiers)) {
      parser_fail(parser, token,
                  "unsupported declarator: type qualifier '%s'",
                  token->spelling);
      return NULL;
    }

    if (!tok_in_keywords(token, decl_specifiers))
      break;
    for (i = 0; decl_specifiers[i] &&
                strcmp(token->spelling, decl_specifiers[i]) != 0; i++)
      ;
    bit = 1u << i;
    parser_take(parser);
    if (!first)
      first = token;

    if (i == SPEC_LONG) {
      /* the second `long` completes `long double` or `long long`; a third,
         a second after `double`, or one beside a clashing type is an
         error */
      if (longs == 2 || (seen & never[SPEC_LONG]) ||
          ((seen & (1u << SPEC_DOUBLE)) && longs == 1)) {
        parser_fail(parser, token,
          longs == 2 ? "too many 'long' specifiers"
                     : "two or more data types in declaration specifiers");
        return NULL;
      }
      longs++;
    } else if ((i == SPEC_SIGNED && (seen & (1u << SPEC_UNSIGNED))) ||
               (i == SPEC_UNSIGNED && (seen & (1u << SPEC_SIGNED)))) {
      parser_fail(parser, token,
        "both 'signed' and 'unsigned' in declaration specifiers");
      return NULL;
    } else if ((i == SPEC_DOUBLE && longs > 1) || (seen & bit) ||
               (seen & never[i])) {
      parser_fail(parser, token,
        "two or more data types in declaration specifiers");
      return NULL;
    }

    seen |= bit;
  }

  if (!first)
    return NULL;

  /* storage classes and qualifiers alone declare nothing */
  if (!seen) {
    parser_fail(parser, first,
                "expected a type specifier in the declaration specifiers");
    return NULL;
  }

  /* the validated combination maps to one canonical type */
  if (seen & (1u << SPEC_VOID))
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
  if (out_storage)
    *out_storage = storage_tok;
  return first;
}

static int binary_precedence(const Token* token) {
  const char* spelling;

  if (!token || token->cclass != TOKEN_CLASS_PUNCT || !token->spelling)
    return 0;

  spelling = token->spelling;
  if (strcmp(spelling, "||") == 0) return 1;
  if (strcmp(spelling, "&&") == 0) return 2;
  if (strcmp(spelling, "|") == 0) return 3;
  if (strcmp(spelling, "^") == 0) return 4;
  if (strcmp(spelling, "&") == 0) return 5;
  if (strcmp(spelling, "==") == 0 || strcmp(spelling, "!=") == 0) return 6;
  if (strcmp(spelling, "<") == 0 || strcmp(spelling, ">") == 0 ||
      strcmp(spelling, "<=") == 0 || strcmp(spelling, ">=") == 0) return 7;
  if (strcmp(spelling, "<<") == 0 || strcmp(spelling, ">>") == 0) return 8;
  if (strcmp(spelling, "+") == 0 || strcmp(spelling, "-") == 0) return 9;
  if (strcmp(spelling, "*") == 0 || strcmp(spelling, "/") == 0 ||
      strcmp(spelling, "%") == 0) return 10;
  return 0;
}

/* ------------------------------------------------------------------ */
/* node registry                                                       */
/* ------------------------------------------------------------------ */

static void parser_release_nodes(Parser* parser) {
  ast_destroy_all(parser->nodes, parser->node_count);
  parser->node_count = 0;
  return;
}

static int parser_register(Parser* parser, Node* node) {
  if (parser->node_count == parser->node_capacity) {
    size_t capacity = parser->node_capacity ? parser->node_capacity * 2 : 64;
    Node** nodes = (Node**)realloc(parser->nodes, capacity * sizeof(Node*));

    if (!nodes)
      return 0;
    parser->nodes = nodes;
    parser->node_capacity = capacity;
  }

  parser->nodes[parser->node_count++] = node;
  return 1;
}

static void node_span_end(Node* node, const Token* end) {
  if (node && end) {
    node->end_line = end->end_line;
    node->end_column = end->end_column;
  }
  return;
}

static Node* parser_node(Parser* parser, int kind, const Token* start) {
  Node* node = (Node*)calloc(1, sizeof(Node));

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

static const Token* parser_expect_punct(Parser* parser, const char* text,
                                        const char* message) {
  const Token* token = parser_peek(parser);

  if (tok_is_punct(token, text))
    return parser_take(parser);

  parser_fail(parser, token, "%s", message);
  return NULL;
}

static const Token* parser_expect_keyword(Parser* parser, const char* text,
                                          const char* message) {
  const Token* token = parser_peek(parser);

  if (tok_is_keyword(token, text))
    return parser_take(parser);

  parser_fail(parser, token, "%s", message);
  return NULL;
}

/* ------------------------------------------------------------------ */
/* grammar                                                             */
/* ------------------------------------------------------------------ */

static Node* parse_expression(Parser* parser);
static Node* parse_assignment_expression(Parser* parser);
static Node* parse_conditional_expression(Parser* parser);
static Node* parse_binary_expression(Parser* parser, int min_precedence);
static Node* parse_unary_expression(Parser* parser);
static Node* parse_postfix_expression(Parser* parser);
static Node* parse_primary_expression(Parser* parser);
static Node* parse_statement(Parser* parser);
static Node* parse_block(Parser* parser);
static int parse_declaration(Parser* parser, const Token* spec, Type* spec_type,
                             const Token* storage_tok, int external,
                             NodeList* out);

/* 6.7.5: the '(' has already been consumed.  A parameter is a specifier
   sequence with a declarator of this slice: plain `*` chains and a name.
   `*out_has_proto` records whether the list gives the parameter types:
   `()` alone is an old-style empty list, `(void)` and a named list are
   prototypes. */
static Node* parse_parameter_list(Parser* parser, int* out_has_proto) {
  NodeList list = { NULL, NULL };
  const Token* token = parser_peek(parser);

  *out_has_proto = 0;

  if (tok_is_punct(token, ")")) {
    parser_take(parser);
    return NULL;
  }

  /* `(void)` names no parameter at all */
  if (tok_is_keyword(token, "void") &&
      tok_is_punct(parser_peek_next(parser), ")")) {
    parser_take(parser);
    parser_take(parser);
    *out_has_proto = 1;
    return NULL;
  }

  int after_comma = 0;

  for (;;) {
    const Token* spec;
    const Token* name;
    Type* spec_type = NULL;
    Node* node;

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
      *out_has_proto = 1;
      return list.head;
    }

    if (tok_is_punct(token, "...")) {
      parser_fail(parser, token, "unsupported variadic parameter list");
      return NULL;
    }

    spec = parse_decl_spec(parser, &spec_type, NULL, 1);
    if (!spec) {
      /* parse_decl_spec diagnosed anything it consumed; a list that
         starts with no specifier at all is diagnosed here */
      parser_fail(parser, token, "expected parameter declaration");
      return NULL;
    }

    /* declarator: a plain `*` chain over the specifier type */
    token = parser_peek(parser);
    while (tok_is_punct(token, "*")) {
      Type* ptr;

      parser_take(parser);
      ptr = type_ptrto(spec_type);
      if (!ptr) {
        parser_fail(parser, NULL, "out of memory");
        return NULL;
      }
      spec_type = ptr;
      token = parser_peek(parser);
      if (tok_in_keywords(token, type_qualifiers)) {
        parser_fail(parser, token,
                    "unsupported declarator: type qualifier '%s'",
                    token->spelling);
        return NULL;
      }
    }

    /* `(void)` is handled before the loop; past that point a bare `void`
       parameter is out of this slice and diagnosed at its specifier */
    if (spec_type == pred_void) {
      parser_fail(parser, spec,
        "unsupported parameter type 'void': this slice checks int "
        "parameters only (unsupported is not invalid C)");
      return NULL;
    }

    name = NULL;
    if (tok_is_ident(token))
      name = parser_take(parser);

    token = parser_peek(parser);
    if (tok_is_punct(token, "(")) {
      parser_fail(parser, token, "unsupported declarator: function declarator");
      return NULL;
    }
    if (tok_is_punct(token, "[")) {
      parser_fail(parser, token, "unsupported declarator: array declarator");
      return NULL;
    }

    node = parser_node(parser, NODE_OBJECT, spec);
    if (!node)
      return NULL;
    node->decl.name = name;
    /* the derived type of the parameter: borrowed predicate, or a
       pointer chain the checker adopts with the function type */
    node->type = spec_type;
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
      *out_has_proto = 1;
      return list.head;
    }

    if (!token) {
      parser_fail(parser, NULL, "expected ')'");
      return NULL;
    }
    parser_fail(parser, token, "expected ',' or ')'");
    return NULL;
  }
}

/*
 * 6.7 / 6.7.8 / 6.9.1: the declaration specifiers have already been consumed
 * and are passed in as `spec` (the first token, for positions) with the
 * derived `spec_type` (borrowed) recorded on every declared entity, and
 * `storage_tok` (NULL when none) the static/extern token.
 * A declarator of this slice is a plain `*` chain and a name; anything
 * else is diagnosed as unsupported at its own token.  The derived type
 * (pointer chain, or a function type when the declarator has a parameter
 * list) and the storage class are recorded on the node.
 * Appends the declared entities to `out`.
 * Returns 0 on success and -1 after a located diagnostic.
 */
/* frees the derived types a failed declaration built — function and
   pointer links, mirroring the walk a successful check adopts and the
   unit later frees; predicate scalars are borrowed and left alone */
static void free_decl_type(Type* type) {
  if (!type)
    return;
  if (type->kind & TYPE_FUNCTION) {
    int i;

    for (i = 0; i < type->param_count; i++)
      free_decl_type(type->param_types[i]);
    free_decl_type(type->ty_func.rtype);
  } else if (type->kind & TYPE_POINTER) {
    free_decl_type(type->ty_ptr);
  } else {
    return;
  }
  type_free(type);
}

static int parse_declaration(Parser* parser, const Token* spec,
                             Type* spec_type, const Token* storage_tok,
                             int external, NodeList* out) {
  int storage = 0;
  int first_declarator = 1;
  /* the items this invocation appended start after the entry tail; a
     failure must release the types they carry before unwinding */
  Node* prior_tail = out->tail;

  if (storage_tok)
    storage = strcmp(storage_tok->spelling, "static") == 0 ? 1 : 2;

  for (;;) {
    const Token* name;
    const Token* token;
    const Node* p;
    Type* decl_type;
    Node* node;
    int i;

    /* declarator: a plain `*` chain over the specifier type */
    decl_type = spec_type;
    token = parser_peek(parser);
    while (tok_is_punct(token, "*")) {
      Type* ptr;

      parser_take(parser);
      ptr = type_ptrto(decl_type);
      if (!ptr) {
        parser_fail(parser, NULL, "out of memory");
        return -1;
      }
      decl_type = ptr;
      token = parser_peek(parser);
      if (tok_in_keywords(token, type_qualifiers)) {
        parser_fail(parser, token,
                    "unsupported declarator: type qualifier '%s'",
                    token->spelling);
        return -1;
      }
    }

    if (tok_is_punct(token, "(")) {
      parser_fail(parser, token, "unsupported declarator: parenthesized declarator");
      return -1;
    }

    if (!token) {
      parser_fail(parser, NULL, "expected identifier");
      return -1;
    }
    if (!tok_is_ident(token)) {
      parser_fail(parser, token, "expected identifier");
      return -1;
    }
    name = parser_take(parser);

    token = parser_peek(parser);

    /* function declarator: a prototype or, at file scope, a definition */
    if (tok_is_punct(token, "(")) {
      Node* params;
      int has_proto = 0;
      int param_count = 0;
      Type** param_types = NULL;
      Type* ftype;

      parser_take(parser);
      params = parse_parameter_list(parser, &has_proto);
      if (parser->failed)
        return -1;

      /* 6.9.1p3: a function definition stands alone; it cannot follow
         another declarator of the same declaration */
      token = parser_peek(parser);
      if (external && !first_declarator && tok_is_punct(token, "{")) {
        Node* item;

        parser_fail(parser, token,
                    "function definition after ',' in a declaration");
        /* the derived types this declaration built are stranded by the
           failure; release them the way a successful check would adopt
           them */
        free_decl_type(decl_type);
        for (item = prior_tail ? prior_tail->next : out->head; item;
             item = item->next)
          free_decl_type(item->type);
        for (item = params; item; item = item->next)
          free_decl_type(item->type);
        return -1;
      }

      for (p = params; p; p = p->next)
        param_count++;
      if (param_count > 0) {
        param_types = calloc((size_t)param_count, sizeof(Type*));
        if (!param_types) {
          parser_fail(parser, NULL, "out of memory");
          return -1;
        }
        for (p = params, i = 0; p; p = p->next, i++)
          param_types[i] = p->type;
      }
      ftype = type_func(decl_type, param_types, param_count, has_proto);
      free(param_types);
      if (!ftype) {
        parser_fail(parser, NULL, "out of memory");
        return -1;
      }

      token = parser_peek(parser);
      if (external && tok_is_punct(token, "{")) {
        Node* body;
        const Node* param;

        /* 6.9.1: every parameter of a definition is named and bound */
        for (param = params; param; param = param->next) {
          if (!param->decl.name) {
            if (!parser->failed) {
              qcc_error_source(parser_source(parser), param->line,
                               param->column, "parameter name omitted");
              parser->failed = 1;
            }
            return -1;
          }
        }

        body = parse_block(parser);

        if (parser->failed)
          return -1;

        node = parser_node(parser, NODE_FUNCTION, spec);
        if (!node)
          return -1;
        node->decl.name = name;
        node->decl.params = params;
        node->decl.body = body;
        /* the function type; its return type is the `*`-decorated
           specifier type */
        node->type = ftype;
        node->storage_class = storage;
        node_span_end(node, parser_last(parser));
        list_append(out, node);
        /* a definition ends the declaration */
        return 0;
      }

      /* prototype declarator: the shared declarator-list tail below
         handles ',' (another declarator) and ';' (end of declaration) */
      node = parser_node(parser, NODE_PROTOTYPE, spec);
      if (!node)
        return -1;
      node->decl.name = name;
      node->decl.params = params;
      node->type = ftype;
      node->storage_class = storage;
      list_append(out, node);
    } else if (tok_is_punct(token, "[")) {
      parser_fail(parser, token, "unsupported declarator: array declarator");
      return -1;
    } else {
      /* object declarator with an optional scalar initializer */
      Node* init = NULL;

      if (tok_is_punct(token, "=")) {
        parser_take(parser);
        init = parse_assignment_expression(parser);
        if (parser->failed)
          return -1;
      }

      node = parser_node(parser, NODE_OBJECT, spec);
      if (!node)
        return -1;
      node->decl.name = name;
      node->decl.init = init;
      /* the pointer chain of the declarator, or the borrowed predicate */
      node->type = decl_type;
      node->storage_class = storage;
      list_append(out, node);
    }

    token = parser_peek(parser);
    if (tok_is_punct(token, ",")) {
      parser_take(parser);
      first_declarator = 0;
      continue;
    }
    if (tok_is_punct(token, ";")) {
      parser_take(parser);
      node_span_end(node, parser_last(parser));
      return 0;
    }

    parser_fail(parser, token, "expected ';'");
    return -1;
  }
}

/* 6.8.2: block scope, `{` is still the current token */
static Node* parse_block(Parser* parser) {
  const Token* open = parser_peek(parser);
  NodeList items = { NULL, NULL };
  Node* block;

  if (!tok_is_punct(open, "{")) {
    parser_fail(parser, open, "expected '{'");
    return NULL;
  }
  parser_take(parser);

  block = parser_node(parser, NODE_BLOCK, open);
  if (!block)
    return NULL;

  for (;;) {
    const Token* token = parser_peek(parser);
    Node* item;

    if (!token) {
      parser_fail(parser, NULL, "expected '}'");
      return NULL;
    }
    if (tok_is_punct(token, "}")) {
      parser_take(parser);
      break;
    }

    if (tok_starts_declaration(token)) {
      Type* spec_type = NULL;
      const Token* storage_tok = NULL;
      const Token* spec = parse_decl_spec(parser, &spec_type, &storage_tok, 0);

      if (!spec) {
        parser_fail(parser, token, "expected declaration specifier");
        return NULL;
      }
      if (parse_declaration(parser, spec, spec_type, storage_tok, 0,
                            &items) != 0)
        return NULL;
      continue;
    }

    item = parse_statement(parser);
    if (parser->failed)
      return NULL;
    list_append(&items, item);
  }

  block->c.ifnode = items.head;
  node_span_end(block, parser_last(parser));
  return block;
}

static Node* parse_statement(Parser* parser) {
  const Token* token = parser_peek(parser);
  const Token* keyword;
  Node* node;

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

  if (tok_is_keyword(token, "if")) {
    Node* cond;
    Node* then_statement;
    Node* else_statement = NULL;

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
    Node* cond;
    Node* body;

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
    Node* body;
    Node* cond;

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
    Node* init = NULL;
    Node* cond = NULL;
    Node* step = NULL;
    Node* body;

    keyword = parser_take(parser);
    if (!parser_expect_punct(parser, "(", "expected '('"))
      return NULL;

    token = parser_peek(parser);
    if (tok_is_punct(token, ";")) {
      parser_take(parser);
    } else if (tok_starts_declaration(token)) {
      NodeList declarations = { NULL, NULL };
      Type* spec_type = NULL;
      const Token* storage_tok = NULL;
      const Token* spec = parse_decl_spec(parser, &spec_type, &storage_tok,
                                           0);

      if (!spec) {
        parser_fail(parser, token, "expected declaration specifier");
        return NULL;
      }
      /* 6.8.5p3: a `for` loop declaration is an implicit block declaration;
         only `auto` storage is allowed there */
      if (storage_tok) {
        parser_fail(parser, storage_tok,
                    "storage class specified in 'for' loop declaration");
        return NULL;
      }
      if (parse_declaration(parser, spec, spec_type, storage_tok, 0,
                            &declarations) != 0)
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
    Node* cond;
    Node* body;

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
    Node* value;
    Node* body;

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
    Node* body;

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
    Node* value = NULL;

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
    const Token* name;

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
    const Token* name = parser_take(parser);
    Node* body;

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
    Node* value = parse_expression(parser);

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

static Node* parse_primary_expression(Parser* parser) {
  const Token* token = parser_peek(parser);
  const Token* taken;
  Node* node;

  if (!token) {
    parser_fail(parser, NULL, "expected expression");
    return NULL;
  }

  if (tok_is_punct(token, "(")) {
    Node* inner;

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

static Node* parse_postfix_expression(Parser* parser) {
  Node* expression = parse_primary_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token* token = parser_peek(parser);
    const Token* taken;
    Node* node;

    if (!token)
      break;

    if (tok_is_punct(token, "(")) {
      NodeList arguments = { NULL, NULL };

      taken = parser_take(parser);
      if (!tok_is_punct(parser_peek(parser), ")")) {
        for (;;) {
          Node* argument = parse_assignment_expression(parser);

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
      Node* index;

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
      const Token* member;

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

static Node* parse_unary_expression(Parser* parser) {
  const Token* token = parser_peek(parser);
  const Token* taken;
  Node* operand;
  Node* node;

  if (!token) {
    parser_fail(parser, NULL, "expected expression");
    return NULL;
  }

  if (tok_is_punct(token, "(") &&
      tok_starts_declaration(parser_peek_next(parser))) {
    Type* type = NULL;

    taken = parser_take(parser);
    if (!parse_decl_spec(parser, &type, NULL, 0))
      return NULL;
    token = parser_peek(parser);
    while (tok_is_punct(token, "*")) {
      Type* ptr;
      parser_take(parser);
      ptr = type_ptrto(type);
      if (!ptr) {
        parser_fail(parser, NULL, "out of memory");
        return NULL;
      }
      type = ptr;
      token = parser_peek(parser);
      if (tok_in_keywords(token, type_qualifiers)) {
        parser_fail(parser, token,
                    "unsupported declarator: type qualifier '%s'",
                    token->spelling);
        return NULL;
      }
    }
    if (!parser_expect_punct(parser, ")", "expected ')'"))
      return NULL;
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
    Type* type = NULL;

    taken = parser_take(parser);
    node = parser_node(parser, NODE_SIZEOF, taken);
    if (!node)
      return NULL;
    node->e.op = taken;

    /* 6.5.3: `sizeof (type-name)` when the paren opens a declaration,
       otherwise a unary expression follows (6.5.3p2); the abstract
       declarator of a type-name is only ever a `*` chain */
    if (tok_is_punct(parser_peek(parser), "(") &&
        tok_starts_declaration(parser_peek_next(parser))) {
      parser_take(parser);
      if (!parse_decl_spec(parser, &type, NULL, 0))
        return NULL;

      token = parser_peek(parser);
      while (tok_is_punct(token, "*")) {
        Type* ptr;

        parser_take(parser);
        ptr = type_ptrto(type);
        if (!ptr) {
          parser_fail(parser, NULL, "out of memory");
          return NULL;
        }
        type = ptr;
        token = parser_peek(parser);
        if (tok_in_keywords(token, type_qualifiers)) {
          parser_fail(parser, token,
                      "unsupported declarator: type qualifier '%s'",
                      token->spelling);
          return NULL;
        }
      }
      if (tok_is_punct(token, "(")) {
        parser_fail(parser, token, "unsupported declarator: function declarator");
        return NULL;
      }
      if (tok_is_punct(token, "[")) {
        parser_fail(parser, token, "unsupported declarator: array declarator");
        return NULL;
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

static Node* parse_binary_expression(Parser* parser, int min_precedence) {
  Node* lhs = parse_unary_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token* token = parser_peek(parser);
    int precedence = binary_precedence(token);
    Node* rhs;
    Node* node;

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

static Node* parse_conditional_expression(Parser* parser) {
  Node* condition = parse_binary_expression(parser, 1);
  const Token* token;
  Node* node;

  if (parser->failed)
    return NULL;

  token = parser_peek(parser);
  if (!tok_is_punct(token, "?"))
    return condition;

  parser_take(parser);
  {
    Node* then_expression = parse_expression(parser);
    Node* else_expression;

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

static Node* parse_assignment_expression(Parser* parser) {
  Node* lhs = parse_conditional_expression(parser);
  const Token* token;
  const Token* op;
  Node* rhs;
  Node* node;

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

static Node* parse_expression(Parser* parser) {
  Node* lhs = parse_assignment_expression(parser);

  if (parser->failed)
    return NULL;

  for (;;) {
    const Token* token = parser_peek(parser);
    Node* rhs;
    Node* node;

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

Parser* parser_create(Lexer* lexer, Symtab* tabref) {
  Parser* parser = (Parser*)calloc(1, sizeof(Parser));

  if (!parser)
    return NULL;

  parser->lexer = lexer;
  parser->tabref = tabref;
  return parser;
}

void parser_destroy(Parser* parser) {
  if (!parser)
    return;

  parser_release_nodes(parser);
  free(parser->nodes);
  parser->nodes = NULL;
  parser->node_capacity = 0;
  free(parser);
  return;
}

Node* parser_run(Parser* parser) {
  NodeList items = { NULL, NULL };
  const Token* start;
  Node* unit;

  if (!parser || !parser->lexer)
    return NULL;

  /* a previous run's tree is released here, exactly once */
  parser_release_nodes(parser);
  parser->index = 0;
  parser->failed = 0;

  start = parser_peek(parser);
  unit = parser_node(parser, NODE_TRANSLATION_UNIT, start);
  if (!unit)
    return NULL;

  for (;;) {
    const Token* token = parser_peek(parser);
    const Token* spec;
    const Token* storage_tok = NULL;
    Type* spec_type = NULL;
    size_t before;

    /* end of the translation unit */
    if (!token)
      break;

    if (!tok_starts_declaration(token)) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }

    before = parser->index;
    spec = parse_decl_spec(parser, &spec_type, &storage_tok, 0);
    if (!spec) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }

    if (parse_declaration(parser, spec, spec_type, storage_tok, 1,
                          &items) != 0)
      return NULL;

    /* every external declaration must consume at least one token */
    if (parser->index == before) {
      parser_fail(parser, token, "expected external declaration");
      return NULL;
    }
  }

  /* an empty translation unit is not a translation unit */
  if (!items.head) {
    parser_fail(parser, NULL, "expected external declaration");
    return NULL;
  }

  unit->decl.body = items.head;
  node_span_end(unit, parser_last(parser));
  return unit;
}
