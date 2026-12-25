#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/error.h"
#include "qcc/literal.h"
#include "qcc/semantics.h"
#include "qcc/target.h"

/*
 * Declaration resolution and expression checking for the int slice.
 *
 * The checker walks the parsed tree once, installs a binding for every
 * declaration in the scope that declaration belongs to, annotates every node
 * with the binding it refers to and with its type, and stops at the first
 * violation with a located diagnostic.
 *
 * Constructs this slice does not model are reported as unsupported.  An
 * unsupported construct is not an invalid one: the diagnostic says so, so a
 * reader never mistakes a gap of this frontend for a C99 constraint
 * violation.
 */

/* a `case` value seen once in one switch body (6.8.1p4) */
typedef struct case_value {
  long long value;
  const Node *node;
  struct case_value *next;
} CaseValue;

/* per-switch case bookkeeping: values are distinct, one `default` at most */
typedef struct {
  CaseValue *values;
  int has_default;
  const Node *default_node;
} SwitchContext;

/* a label or a goto, remembered with the statement that spelled it */
typedef struct label_ref {
  const Token *name;
  const Node *node;
  struct label_ref *next;
} LabelRef;

/* labels and gotos of one function body; label names are function-scoped
   (6.8.1p3), so each body resolves within itself */
typedef struct function_labels {
  LabelRef *labels;
  LabelRef *gotos;
  struct function_labels *next;
} FunctionLabels;

typedef struct {
  Unit *unit;
  Source *source;
  Symtab *table;
  const Target *target;
  Type *return_type;          /* return type of the function being checked */
  int next_id;                /* next binding id, ids start at 1 */
  int failed;                 /* a diagnostic has been reported */
  int loop_depth;             /* iteration statements enclosing this one */
  SwitchContext *switch_ctx;  /* innermost enclosing switch, NULL outside */
  FunctionLabels *function;   /* body being walked, NULL outside one */
  FunctionLabels *functions;  /* every walked body, resolved at unit end */
  const Token *function_name; /* name of the function body being walked */
} Checker;

static void check_items(Checker *checker, Node *items);
static void check_statement(Checker *checker, Node *node);
static void check_decl(Checker *checker, Node *node, int is_parameter);
static Type *check_expr(Checker *checker, Node *node);

/* --- diagnostics ------------------------------------------------------- */

static int report(Checker *checker, const Token *token, Source *origin,
                  int line, int column, const char *fmt, va_list args) {
  char message[512];

  vsnprintf(message, sizeof message, fmt, args);
  checker->failed = 1;

  if (token)
    return qcc_error_token(checker->source, token, "%s", message);
  return qcc_error_source(origin ? origin : checker->source,
                          line > 0 ? line : 1, column > 0 ? column : 1, "%s",
                          message);
}

static int fail_token(Checker *checker, const Token *token, const char *fmt,
                      ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = report(checker, token, NULL, 0, 0, fmt, args);
  va_end(args);
  return status;
}

static int fail_node(Checker *checker, const Node *node, const char *fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = report(checker, NULL, node ? node->origin : NULL,
                  node ? node->line : 1, node ? node->column : 1, fmt, args);
  va_end(args);
  return status;
}

/* --- small helpers ----------------------------------------------------- */

static const char *token_text(const Token *token) {
  if (!token)
    return "?";
  return symbol_name(token) ? symbol_name(token) : "?";
}

/* --- typo suggestions -------------------------------------------------- */

/*
 * Bounded edit distance between two identifiers, accepting one adjacent
 * transposition as a single edit.  Case differences count as one edit
 * during distance computation but are folded for the comparison below, so
 * a name that differs only by case still gets suggested.
 */
static int suggest_distance(const char *left, const char *right) {
  size_t n = strlen(left);
  size_t m = strlen(right);
  int prev[128], cur[128], prev2[128];
  size_t i, j;

  if (n >= 128 || m >= 128)
    return 1000;
  for (j = 0; j <= m; j++)
    prev[j] = (int)j;
  prev2[0] = 0;
  for (i = 1; i <= n; i++) {
    unsigned char a = (unsigned char)left[i - 1];
    cur[0] = (int)i;
    if (a >= 'A' && a <= 'Z')
      a = (unsigned char)(a - 'A' + 'a');
    for (j = 1; j <= m; j++) {
      unsigned char b = (unsigned char)right[j - 1];
      int cost;
      int value;
      if (b >= 'A' && b <= 'Z')
        b = (unsigned char)(b - 'A' + 'a');
      cost = a == b ? 0 : 1;
      value = prev[j] + 1;
      if (cur[j - 1] + 1 < value)
        value = cur[j - 1] + 1;
      if (prev[j - 1] + cost < value)
        value = prev[j - 1] + cost;
      if (i > 1 && j > 1) {
        unsigned char a_prev = (unsigned char)left[i - 2];
        unsigned char b_prev = (unsigned char)right[j - 2];
        if (a_prev >= 'A' && a_prev <= 'Z')
          a_prev = (unsigned char)(a_prev - 'A' + 'a');
        if (b_prev >= 'A' && b_prev <= 'Z')
          b_prev = (unsigned char)(b_prev - 'A' + 'a');
        if (a == b_prev && a_prev == b && prev2[j - 2] + 1 < value)
          value = prev2[j - 2] + 1;
      }
      cur[j] = value;
    }
    if (i > 1) {
      for (j = 0; j <= m; j++)
        prev2[j] = prev[j];
    } else {
      for (j = 0; j <= m; j++)
        prev2[j] = prev[j];
    }
    for (j = 0; j <= m; j++)
      prev[j] = cur[j];
  }
  return prev[m];
}

static int suggest_threshold(const char *name) {
  size_t length = strlen(name);
  if (length <= 1)
    return 0;
  if (length <= 3)
    return 1;
  if (length <= 7)
    return 2;
  return 3;
}

static int suggest_consider(const char *name, const char *candidate, char *best,
                            size_t best_size, int *best_distance) {
  int limit = suggest_threshold(name);
  int distance;

  if (!candidate || !*candidate || strcmp(candidate, name) == 0)
    return 0;
  distance = suggest_distance(name, candidate);
  if (distance > limit)
    return 0;
  if (distance < *best_distance ||
      (distance == *best_distance && best[0] && strcmp(candidate, best) < 0)) {
    snprintf(best, best_size, "%s", candidate);
    *best_distance = distance;
    return 1;
  }
  return 0;
}

static int suggest_scope_name(Scope *scope, const char *name, char *best,
                              size_t best_size) {
  Scope *current;
  int found = 0;
  int best_distance = 1000;

  best[0] = '\0';
  for (current = scope; current; current = current->upref) {
    Hashmap *map = current->lookup;
    size_t i;
    if (!map)
      continue;
    for (i = 0; i < map->capacity; i++) {
      Entry *entry = &map->entries[i];
      if (!entry->key || !entry->value || entry->value == HASHMAP_TOMB)
        continue;
      if (suggest_consider(name, entry->key, best, best_size, &best_distance))
        found = 1;
    }
  }
  return found;
}

static int suggest_field_name(Type *comp, const char *name, char *best,
                              size_t best_size, int *best_distance) {
  Field *field;
  int found = 0;

  if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION)))
    return 0;
  for (field = comp->ty_comp.fields; field; field = field->next) {
    if (field->name && field->name->spelling) {
      if (suggest_consider(name, field->name->spelling, best, best_size,
                           best_distance))
        found = 1;
    } else if (!field->name) {
      found |=
          suggest_field_name(field->type, name, best, best_size, best_distance);
    }
  }
  return found;
}

static void append_suggestion(char *message, size_t size,
                              const char *suggestion) {
  size_t used;
  if (!suggestion || !*suggestion)
    return;
  used = strlen(message);
  if (used >= size)
    return;
  snprintf(message + used, size - used, "; did you mean '%s'?", suggestion);
}

static const char *callable_name(const Node *callee) {
  const Token *token = NULL;

  if (!callee)
    return NULL;
  if (callee->kind == NODE_IDENT)
    token = callee->ident.name;
  else if (callee->kind == NODE_ACCESS)
    token = callee->access.member;
  if (!token || !symbol_name(token))
    return NULL;
  return symbol_name(token);
}

static int argument_count(const Node *args) {
  int count = 0;
  for (; args; args = args->next)
    count++;
  return count;
}

static void note_previous_declaration(Checker *checker,
                                      const Symbol *existing) {
  if (!existing || !existing->ident)
    return;
  qcc_error_note_token(checker->source, existing->ident,
                       "previous declaration of '%s' was here",
                       token_text(existing->ident));
}

/* first token of an expression, used to locate a diagnostic */
static const Token *node_token(const Node *node) {
  if (!node)
    return NULL;

  switch (node->kind) {
  case NODE_IDENT:
    return node->ident.name;
  case NODE_CONST:
  case NODE_STRING:
    return node->v.value;
  case NODE_OBJECT:
  case NODE_PROTOTYPE:
  case NODE_FUNCTION:
    return node->decl.name;
  case NODE_LABEL:
  case NODE_GOTO:
    return node->label;
  case NODE_ACCESS:
    return node->access.op ? node->access.op : node_token(node->access.object);
  case NODE_CALL:
    return node_token(node->f.name);
  case NODE_BINARY:
  case NODE_UNARY:
  case NODE_POSTFIX:
  case NODE_ASSIGN:
  case NODE_SUBSCRIPT:
  case NODE_TYPECAST:
  case NODE_SIZEOF:
    return node->e.op ? node->e.op : node_token(node->e.lhs);
  case NODE_TERNARY:
  case NODE_IF:
  case NODE_WHILE:
  case NODE_DO:
  case NODE_SWITCH:
  case NODE_CASE:
  case NODE_EXPR:
  case NODE_RETURN:
    return node_token(node->c.cond);
  case NODE_FOR:
    return node_token(node->loop.init) ? node_token(node->loop.init)
                                       : node_token(node->loop.cond);
  default:
    return NULL;
  }
}

/*
 * Strip the pointer chain of a declarator type down to its base: the parser
 * builds one TYPE_POINTER level per '*' of the declarator.
 */
static const Type *decl_base_type(const Type *type) {
  while (type && (type->kind & TYPE_POINTER || type->kind & TYPE_ARRAY)) {
    if (type->kind & TYPE_POINTER)
      type = type->ty_ptr;
    else
      type = type->ty_array.atype;
  }
  return type;
}

/*
 * The slice still checks integer declarations only, but a pointer decorated
 * with any number of '*' is usable in full as long as its base is an integer
 * type, or 'void' for the generic pointer the standard calls "pointer to
 * void" (the base itself must never be used as a value).
 */
static int base_type_supported(const Type *type) {
  const Type *base = decl_base_type(type);

  if (TYPE_IS_FLOATING(base))
    return 1;
  if (TYPE_IS_INTEGER(base))
    return 1;
  if (TYPE_IS_AGGREGATE(base) || base->kind == TYPE_ENUM)
    return 1;
  if (base != type && (base->kind & (TYPE_VOID | TYPE_FUNCTION)))
    return 1;
  return 0;
}

/*
 * The parser builds derived types itself (pointer chains and function types)
 * while the checker owns the unit's type list, so adopt every parser-made
 * type exactly once: function types adopt their return type and parameter
 * chains, pointer chains adopt their own levels, and specifier singletons
 * (never heap allocated) stop the walk.  Parameters are adopted through the
 * function type that references them, never through the parameter node.
 */
static int adopt_decl_type(Unit *unit, Type *type) {
  int status;
  size_t i;

  if (!type || type->builtin || type->owned)
    return 0;
  if (type->kind & TYPE_FUNCTION) {
    status = unit_own_type(unit, type);
    if (status != 0)
      return status;
    status = adopt_decl_type(unit, type->ty_func.rtype);
    if (status != 0)
      return status;
    for (i = 0; i < (size_t)type->param_count; i++) {
      status = adopt_decl_type(unit, type->param_types[i]);
      if (status != 0)
        return status;
    }
    return 0;
  }
  if (type->kind & TYPE_POINTER) {
    status = unit_own_type(unit, type);
    if (status != 0)
      return status;
    return adopt_decl_type(unit, type->ty_ptr);
  }
  if (type->kind & TYPE_ARRAY) {
    status = unit_own_type(unit, type);
    if (status != 0)
      return status;
    return adopt_decl_type(unit, type->ty_array.atype);
  }
  if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
    Field *f;
    status = unit_own_type(unit, type);
    if (status != 0)
      return status;
    for (f = type->ty_comp.fields; f; f = f->next) {
      status = adopt_decl_type(unit, f->type);
      if (status != 0)
        return status;
    }
    return 0;
  }
  if (type->kind & TYPE_ENUM) {
    return unit_own_type(unit, type);
  }
  return 0;
}

/*
 * Composite type rule for redeclarations, one direction only: a function
 * declared without a prototype accepts any later compatible prototype and
 * adopts it, but a function already declared with a prototype rejects a
 * later prototype-less declaration, so 'int f(); int f(int);' is accepted
 * while 'int f(int); int f();' still conflicts.
 */
static int types_compatible(const Symbol *existing, Type *type) {
  if (type_iseq(existing->type, type))
    return 1;
  if ((existing->type->kind & TYPE_FUNCTION) && (type->kind & TYPE_FUNCTION) &&
      type_iseq(existing->type->ty_func.rtype, type->ty_func.rtype)) {
    if (!existing->type->ty_func.has_prototype && type->ty_func.has_prototype)
      return 2;
    if (existing->type->ty_func.has_prototype && !type->ty_func.has_prototype)
      return 1;
  }
  return 0;
}

/* 6.3.2.3p3: an integer constant expression with value 0 converts to a
 * pointer; casts are out of scope, so only plain constants qualify. */
static int is_null_ptr_const(const Node *node) {
  const Token *token;

  if (!node || node->kind != NODE_CONST)
    return 0;
  token = node->v.value;
  return (token && token->spelling && token->cclass != TOKEN_CLASS_CHAR &&
          !strchr(token->spelling, '.') &&
          strtoull(token->spelling, NULL, 0) == 0)
             ? 1
             : 0;
}

/* GCC accepts assignment/argument conversion between pointers whose
 * targets differ only in signedness (int32_t * <- uint32_t *) without
 * -pedantic-errors, diagnosing only -Wpointer-sign.  Csmith emits these
 * freely.  Distinct pointee kinds/ranges stay incompatible. */
static int pointer_targets_differ_only_in_sign(const Type *dst,
                                               const Type *src) {
  const Type *dp = dst ? dst->ty_ptr : NULL;
  const Type *sp = src ? src->ty_ptr : NULL;
  if (!dp || !sp || dp->kind != sp->kind || dp->sign == sp->sign)
    return 0;
  return (dp->kind & TYPE_CAT_INTEGER) != 0 &&
         (sp->kind & TYPE_CAT_INTEGER) != 0 && dp->size == sp->size;
}
static int type_assignable(Type *dst, Type *src, const Node *src_node) {
  if (!dst || !src)
    return 0;
  if (type_iseq(dst, src))
    return 1;
  /* both arithmetic types: converted by the usual arithmetic conversions */
  if ((TYPE_IS_INTEGER(dst) || TYPE_IS_FLOATING(dst)) &&
      (TYPE_IS_INTEGER(src) || TYPE_IS_FLOATING(src)))
    return 1;
  /* 6.5.16.1p1: 'void *' converts to and from any object pointer; a null
   * pointer constant converts to any pointer.  GCC also accepts pointer
   * targets that differ only in signedness; other pointer chains stay
   * incompatible. */
  if ((dst->kind & TYPE_POINTER) && (src->kind & TYPE_POINTER))
    return (type_isvoid(dst->ty_ptr) || type_isvoid(src->ty_ptr) ||
            pointer_targets_differ_only_in_sign(dst, src))
               ? 1
               : 0;
  if ((dst->kind & TYPE_POINTER) && is_null_ptr_const(src_node))
    return 1;
  return 0;
}

static int is_modifiable(Checker *checker, Node *node) {
  Symbol *symbol;

  if (node && node->kind == NODE_INITIALIZER && node->type) {
    node->sem_flags |= SEM_LVALUE;
    (void)checker;
    return 1;
  }
  if (node && (node->kind == NODE_ACCESS || node->kind == NODE_SUBSCRIPT)) {
    node->sem_flags |= SEM_LVALUE;
    (void)checker;
    return 1;
  }
  if (node && node->kind == NODE_UNARY && node->sem_op &&
      strcmp(node->sem_op, "deref") == 0 && node->e.lhs && node->e.lhs->type &&
      (node->e.lhs->type->kind & TYPE_POINTER)) {
    node->sem_flags |= SEM_LVALUE;
    return 1;
  }
  if (!node || node->kind != NODE_IDENT || !node->symbol)
    return 0;

  symbol = node->symbol;
  if (symbol->kind != SYMBOL_OBJECT || symbol->is_enum_const)
    return 0;

  node->sem_flags |= SEM_LVALUE;
  (void)checker;
  return 1;
}

/* --- operator names ---------------------------------------------------- */

static const char *binary_opname(const char *op) {
  if (!op)
    return NULL;
  if (!strcmp(op, "+"))
    return "add";
  if (!strcmp(op, "-"))
    return "sub";
  if (!strcmp(op, "*"))
    return "mul";
  if (!strcmp(op, "/"))
    return "div";
  if (!strcmp(op, "%"))
    return "mod";
  if (!strcmp(op, "<<"))
    return "shl";
  if (!strcmp(op, ">>"))
    return "shr";
  if (!strcmp(op, "&"))
    return "and";
  if (!strcmp(op, "|"))
    return "or";
  if (!strcmp(op, "^"))
    return "xor";
  if (!strcmp(op, "=="))
    return "eq";
  if (!strcmp(op, "!="))
    return "ne";
  if (!strcmp(op, "<"))
    return "lt";
  if (!strcmp(op, ">"))
    return "gt";
  if (!strcmp(op, "<="))
    return "le";
  if (!strcmp(op, ">="))
    return "ge";
  if (!strcmp(op, "&&"))
    return "logand";
  if (!strcmp(op, "||"))
    return "logor";
  if (!strcmp(op, ","))
    return "comma";
  return NULL;
}

static int is_comparison(const char *op) {
  return op && (!strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "<") ||
                !strcmp(op, ">") || !strcmp(op, "<=") || !strcmp(op, ">="));
}

static int is_logical(const char *op) {
  return op && (!strcmp(op, "&&") || !strcmp(op, "||"));
}

static const char *unary_opname(const char *op) {
  if (!op)
    return NULL;
  if (!strcmp(op, "+"))
    return "pos";
  if (!strcmp(op, "-"))
    return "neg";
  if (!strcmp(op, "~"))
    return "bitnot";
  if (!strcmp(op, "!"))
    return "lognot";
  if (!strcmp(op, "++"))
    return "inc";
  if (!strcmp(op, "--"))
    return "dec";
  return NULL;
}

static const char *assign_opname(const char *op) {
  if (!op)
    return NULL;
  if (!strcmp(op, "="))
    return "assign";
  if (!strcmp(op, "+="))
    return "add_assign";
  if (!strcmp(op, "-="))
    return "sub_assign";
  if (!strcmp(op, "*="))
    return "mul_assign";
  if (!strcmp(op, "/="))
    return "div_assign";
  if (!strcmp(op, "%="))
    return "mod_assign";
  if (!strcmp(op, "<<="))
    return "shl_assign";
  if (!strcmp(op, ">>="))
    return "shr_assign";
  if (!strcmp(op, "&="))
    return "and_assign";
  if (!strcmp(op, "|="))
    return "or_assign";
  if (!strcmp(op, "^="))
    return "xor_assign";
  return NULL;
}

/* --- constants --------------------------------------------------------- */

static Type *pred_for(TargetTypeId id) {
  switch (id) {
  case TARGET_TYPE_VOID:
    return pred_void;
  case TARGET_TYPE_BOOL:
    return pred_bool;
  case TARGET_TYPE_CHAR:
    return pred_char;
  case TARGET_TYPE_UCHAR:
    return pred_uchar;
  case TARGET_TYPE_SHORT:
    return pred_short;
  case TARGET_TYPE_USHORT:
    return pred_ushort;
  case TARGET_TYPE_INT:
    return pred_int;
  case TARGET_TYPE_UINT:
    return pred_uint;
  case TARGET_TYPE_LONG:
    return pred_long;
  case TARGET_TYPE_ULONG:
    return pred_ulong;
  case TARGET_TYPE_LLONG:
    return pred_llong;
  case TARGET_TYPE_ULLONG:
    return pred_ullong;
  case TARGET_TYPE_FLOAT:
    return pred_float;
  case TARGET_TYPE_DOUBLE:
    return pred_double;
  case TARGET_TYPE_LDOUBLE:
    return pred_ldouble;
  case TARGET_TYPE_ENUM:
    return pred_enum;
  default:
    return NULL;
  }
}

static int value_fits(const TargetTypeInfo *info, unsigned long long value) {
  if (!info || !info->is_integer)
    return 0;
  return value <= info->max_value;
}

/*
 * Type of an integer constant (6.4.4.1).  The candidate types and their
 * ranges come from the target profile, never from the host.
 */
static Type *check_constant(Checker *checker, Node *node) {
  const Token *token = node->v.value;
  const char *spelling = (token && token->spelling) ? token->spelling : "";
  unsigned long long value;
  int longs = 0;
  int unsigned_suffix = 0;
  Type *type = NULL;
  size_t i;

  if (!token) {
    fail_node(checker, node, "cannot resolve the spelling of this constant");
    return NULL;
  }

  if (token->cclass == TOKEN_CLASS_CHAR) {
    int64_t value;
    if (literal_decode_char(spelling, &value) != LITERAL_OK) {
      fail_token(checker, token, "invalid character constant '%s'", spelling);
      return NULL;
    }
    (void)value;
    node->type = pred_int;
    return pred_int;
  }

  {
    int isf = 0, islong = 0;
    int kind = literal_classify_float_spelling(spelling, &isf, &islong);
    if (kind != 0) {
      if (kind < 0) {
        fail_token(checker, token, "malformed floating constant '%s'",
                   spelling);
        return NULL;
      }
      if (islong) {
        fail_token(checker, token, "unsupported long double constant '%s'",
                   spelling);
        return NULL;
      }
      node->type = isf ? pred_float : pred_double;
      return node->type;
    }
  }

  {
    LiteralIntInfo info;
    int status = literal_parse_int(spelling, &info);
    if (status == LITERAL_INT_TOO_LARGE) {
      fail_token(checker, token,
                 "integer constant '%s' is too large for its type", spelling);
      return NULL;
    }
    if (status != LITERAL_INT_OK) {
      fail_token(checker, token, "malformed integer constant '%s'", spelling);
      return NULL;
    }
    value = info.value;
    longs = info.longs;
    unsigned_suffix = info.unsigned_suffix;
  }

  {
    /*
     * 6.4.4.1p5: the type is the first listed candidate that can represent
     * the value; decimal constants take signed types only.
     */
    static const TargetTypeId decimal_none[] = {
        TARGET_TYPE_INT, TARGET_TYPE_LONG, TARGET_TYPE_LLONG,
        TARGET_TYPE_COUNT};
    static const TargetTypeId decimal_u[] = {
        TARGET_TYPE_UINT, TARGET_TYPE_ULONG, TARGET_TYPE_ULLONG,
        TARGET_TYPE_COUNT};
    static const TargetTypeId decimal_l[] = {
        TARGET_TYPE_LONG, TARGET_TYPE_LLONG, TARGET_TYPE_COUNT};
    static const TargetTypeId decimal_ll[] = {TARGET_TYPE_LLONG,
                                              TARGET_TYPE_COUNT};
    static const TargetTypeId decimal_ul[] = {
        TARGET_TYPE_ULONG, TARGET_TYPE_ULLONG, TARGET_TYPE_COUNT};
    static const TargetTypeId decimal_ull[] = {TARGET_TYPE_ULLONG,
                                               TARGET_TYPE_COUNT};
    static const TargetTypeId based_none[] = {
        TARGET_TYPE_INT,   TARGET_TYPE_UINT,  TARGET_TYPE_LONG,
        TARGET_TYPE_ULONG, TARGET_TYPE_LLONG, TARGET_TYPE_ULLONG,
        TARGET_TYPE_COUNT};
    static const TargetTypeId based_u[] = {TARGET_TYPE_UINT, TARGET_TYPE_ULONG,
                                           TARGET_TYPE_ULLONG,
                                           TARGET_TYPE_COUNT};
    static const TargetTypeId based_l[] = {
        TARGET_TYPE_LONG, TARGET_TYPE_ULONG, TARGET_TYPE_LLONG,
        TARGET_TYPE_ULLONG, TARGET_TYPE_COUNT};
    static const TargetTypeId based_ll[] = {
        TARGET_TYPE_LLONG, TARGET_TYPE_ULLONG, TARGET_TYPE_COUNT};
    static const TargetTypeId based_ul[] = {
        TARGET_TYPE_ULONG, TARGET_TYPE_ULLONG, TARGET_TYPE_COUNT};
    static const TargetTypeId based_ull[] = {TARGET_TYPE_ULLONG,
                                             TARGET_TYPE_COUNT};
    const TargetTypeId *candidates;

    if (spelling[0] != '0') {
      if (longs == 2)
        candidates = unsigned_suffix ? decimal_ull : decimal_ll;
      else if (longs == 1)
        candidates = unsigned_suffix ? decimal_ul : decimal_l;
      else
        candidates = unsigned_suffix ? decimal_u : decimal_none;
    } else {
      if (longs == 2)
        candidates = unsigned_suffix ? based_ull : based_ll;
      else if (longs == 1)
        candidates = unsigned_suffix ? based_ul : based_l;
      else
        candidates = unsigned_suffix ? based_u : based_none;
    }

    for (i = 0; candidates[i] != TARGET_TYPE_COUNT; i++) {
      const TargetTypeInfo *info =
          target_type_info(checker->target, candidates[i]);
      if (value_fits(info, value)) {
        type = pred_for(candidates[i]);
        break;
      }
    }
  }

  if (!type) {
    fail_token(
        checker, token,
        "integer constant '%s' does not fit any integer type of this target",
        spelling);
    return NULL;
  }

  node->type = type;
  return type;
}

/* --- expressions ------------------------------------------------------- */

/* 6.3.1.1p2 integer promotions: on LP64 `int` represents every value of
   the narrower types, so they all promote to int and the unsigned-int
   fallback of the standard rule never applies */
static Type *promote_integer(Type *type) {
  int rank;

  if (!type)
    return type;
  if (type->kind & (TYPE_ENUM | TYPE_BOOL))
    return pred_int;
  rank = type_rank(type);
  return (rank > 0 && rank < type_rank(pred_int)) ? pred_int : type;
}

static Type *decay_array_type(Checker *checker, Type *type) {
  Type *ptr;
  if (!type)
    return type;
  if (type->kind & TYPE_ARRAY) {
    if (!type->ty_array.atype)
      return type;
    ptr = type_ptrto(type->ty_array.atype);
  } else if (type->kind & TYPE_FUNCTION) {
    ptr = type_ptrto(type);
  } else {
    return type;
  }
  if (!ptr)
    return NULL;
  if (unit_own_type(checker->unit, ptr) != 0) {
    type_free(ptr);
    return NULL;
  }
  return ptr;
}

static int is_aggregate_sem(const Type *t) {
  return t && (t->kind & (TYPE_STRUCT | TYPE_UNION | TYPE_ARRAY));
}

static void annotate_value(Node *n, Type *target) {
  if (!n)
    return;
  n->conv_kind = SEM_CONV_VALUE;
  n->conv_type = target;
}

static void annotate_truth(Node *n) {
  if (!n)
    return;
  n->conv_kind = SEM_CONV_TRUTH;
  n->conv_type = pred_int;
}

static Type *promote_for_op(Type *t) {
  if (!t)
    return t;
  if (TYPE_IS_INTEGER(t))
    return promote_integer(t);
  return t;
}

static Type *check_binary(Checker *checker, Node *node) {
  const char *op =
      (node->e.op && node->e.op->spelling) ? node->e.op->spelling : "?";
  Type *lhs = check_expr(checker, node->e.lhs);
  Type *rhs;
  Type *result;
  int lptr;
  int rptr;

  if (checker->failed)
    return NULL;

  rhs = check_expr(checker, node->e.rhs);
  if (checker->failed)
    return NULL;

  if (!lhs || !rhs) {
    fail_token(
        checker, node->e.op,
        "unsupported operand for '%s': this slice checks int expressions only "
        "(unsupported is not invalid C)",
        op);
    return NULL;
  }

  lhs = decay_array_type(checker, lhs);
  rhs = decay_array_type(checker, rhs);
  if (!lhs || !rhs) {
    fail_node(checker, node, "out of memory");
    return NULL;
  }
  if (TYPE_IS_INTEGER(lhs))
    lhs = promote_integer(lhs);
  if (TYPE_IS_INTEGER(rhs))
    rhs = promote_integer(rhs);
  if (strcmp(op, ",") == 0) {
    node->sem_op = "comma";
    node->type = rhs;
    if (!is_aggregate_sem(rhs))
      annotate_value(node->e.rhs, rhs);
    return rhs;
  }
  lptr = (lhs->kind & TYPE_POINTER) != 0;
  rptr = (rhs->kind & TYPE_POINTER) != 0;
  /* GCC compares pointers even when their target types differ (with
   * -Wcompare-distinct-pointer-types), and allows a null pointer constant
   * on either side.  Void pointers and identical pointers are the
   * strict-C subset of the same rule. */
  if (!((TYPE_IS_INTEGER(lhs) || TYPE_IS_FLOATING(lhs)) &&
        (TYPE_IS_INTEGER(rhs) || TYPE_IS_FLOATING(rhs)))) {
    int pointer_cmp = 0;

    if ((strcmp(op, "+") == 0 || strcmp(op, "-") == 0) && lptr &&
        TYPE_IS_INTEGER(rhs)) {
      node->sem_op = binary_opname(op);
      node->type = lhs;
      annotate_value(node->e.lhs, lhs);
      annotate_value(node->e.rhs, pred_long);
      node->op_type = pred_long;
      return lhs;
    }
    if (strcmp(op, "+") == 0 && rptr && TYPE_IS_INTEGER(lhs)) {
      node->sem_op = "add";
      node->type = rhs;
      annotate_value(node->e.lhs, pred_long);
      annotate_value(node->e.rhs, rhs);
      node->op_type = pred_long;
      return rhs;
    }
    if (strcmp(op, "-") == 0 && lptr && rptr && type_iseq(lhs, rhs)) {
      node->sem_op = "sub";
      node->type = pred_long;
      annotate_value(node->e.lhs, lhs);
      annotate_value(node->e.rhs, rhs);
      node->op_type = pred_long;
      return pred_long;
    }
    if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0 ||
        strcmp(op, "<") == 0 || strcmp(op, "<=") == 0 || strcmp(op, ">") == 0 ||
        strcmp(op, ">=") == 0) {
      pointer_cmp = (lptr && rptr) ||
                    (lptr && is_null_ptr_const(node->e.rhs)) ||
                    (rptr && is_null_ptr_const(node->e.lhs));
    }
    if (is_logical(op) && (TYPE_IS_INTEGER(lhs) || lptr) &&
        (TYPE_IS_INTEGER(rhs) || rptr))
      pointer_cmp = 1;
    if (!pointer_cmp) {
      fail_token(checker, node->e.op,
                 "unsupported operand for '%s': this slice checks int "
                 "expressions only "
                 "(unsupported is not invalid C)",
                 op);
      return NULL;
    }
  }

  if (is_logical(op)) {
    annotate_truth(node->e.lhs);
    annotate_truth(node->e.rhs);
    node->op_type = NULL;
  } else if (lptr || rptr) {
    Type *common = lptr ? lhs : rhs;
    annotate_value(node->e.lhs, common);
    annotate_value(node->e.rhs, common);
    node->op_type = common;
  } else if (is_comparison(op)) {
    Type *common = type_conv(lhs, rhs);
    annotate_value(node->e.lhs, common);
    annotate_value(node->e.rhs, common);
    node->op_type = common;
  } else if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
    Type *common = promote_integer(lhs);
    annotate_value(node->e.lhs, common);
    annotate_value(node->e.rhs, common);
    node->op_type = common;
  } else {
    Type *common = type_conv(lhs, rhs);
    annotate_value(node->e.lhs, common);
    annotate_value(node->e.rhs, common);
    node->op_type = common;
  }

  node->sem_op = binary_opname(op);

  if (is_comparison(op) || is_logical(op))
    result = pred_int;
  else if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0)
    /* 6.5.7p3: both operands need integer type (checked above), but the
       result has the promoted type of the left operand alone */
    result = promote_integer(lhs);
  else
    result = type_conv(lhs, rhs);

  node->type = result;
  return result;
}

static Type *check_unary(Checker *checker, Node *node) {
  const char *op =
      (node->e.op && node->e.op->spelling) ? node->e.op->spelling : "?";
  Type *operand;

  if (strcmp(op, "&") == 0) {
    operand = check_expr(checker, node->e.lhs);
    if (checker->failed)
      return NULL;
    if (!operand || !is_modifiable(checker, node->e.lhs)) {
      fail_token(checker, node->e.op, "operand of '&' is not an lvalue");
      return NULL;
    }
    {
      Type *pointed = type_ptrto(operand);
      if (!pointed || unit_own_type(checker->unit, pointed) != 0) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      node->sem_op = "addr";
      node->type = pointed;
      return pointed;
    }
  }

  if (strcmp(op, "*") == 0) {
    Type *pointee;
    operand = check_expr(checker, node->e.lhs);
    if (checker->failed)
      return NULL;
    operand = decay_array_type(checker, operand);
    if (!operand) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
    if (!(operand->kind & TYPE_POINTER)) {
      fail_token(checker, node->e.op, "indirection requires a pointer operand");
      return NULL;
    }
    pointee = type_ptrfrom(operand);
    if (!pointee || type_isvoid(pointee)) {
      fail_token(checker, node->e.op, "unsupported pointer indirection type");
      return NULL;
    }
    node->sem_op = "deref";
    node->type = pointee;
    if (!type_isfunc(pointee))
      node->sem_flags |= SEM_LVALUE;
    annotate_value(node->e.lhs, operand);
    return pointee;
  }

  operand = check_expr(checker, node->e.lhs);
  if (checker->failed)
    return NULL;

  if (!operand || (!TYPE_IS_INTEGER(operand) && !TYPE_IS_FLOATING(operand) &&
                   !(operand->kind & TYPE_POINTER))) {
    fail_token(
        checker, node->e.op,
        "unsupported operand for unary '%s': this slice checks int expressions "
        "only (unsupported is not invalid C)",
        op);
    return NULL;
  }

  if (strcmp(op, "++") == 0 || strcmp(op, "--") == 0) {
    if (!is_modifiable(checker, node->e.lhs)) {
      fail_token(checker, node_token(node->e.lhs),
                 "operand of unary '%s' is not a modifiable lvalue", op);
      return NULL;
    }
    node->sem_op = unary_opname(op);
    node->type = operand;
    node->op_type =
        TYPE_IS_INTEGER(operand) ? promote_integer(operand) : operand;
    return operand;
  }

  if (!TYPE_IS_INTEGER(operand) && !TYPE_IS_FLOATING(operand) &&
      strcmp(op, "!") != 0) {
    fail_token(
        checker, node->e.op,
        "unsupported operand for unary '%s': this slice checks int expressions "
        "only (unsupported is not invalid C)",
        op);
    return NULL;
  }

  node->sem_op = unary_opname(op);
  if (strcmp(op, "!") == 0) {
    node->type = pred_int;
    annotate_truth(node->e.lhs);
  } else if (TYPE_IS_FLOATING(operand)) {
    node->type = operand;
    annotate_value(node->e.lhs, node->type);
  } else {
    node->type = type_conv(operand, pred_int);
    annotate_value(node->e.lhs, node->type);
  }
  return node->type;
}

/*
 * 6.5.3p4: `sizeof` yields the size of its operand's type; the operand of
 * the expression form is an unevaluated type query, so checking the
 * sub-expression is enough.  The result folds to the target size with
 * type `unsigned long`, the type `size_t` has on LP64; the value itself
 * is only observable through the dump, which reads the operand's size.
 */
static Type *check_sizeof(Checker *checker, Node *node) {
  Type *operand;

  if (node->sem_op && strcmp(node->sem_op, "offsetof") == 0) {
    node->type = pred_ulong;
    return pred_ulong;
  }
  if (node->e.lhs) {
    operand = check_expr(checker, node->e.lhs);
    if (checker->failed)
      return NULL;
  } else {
    /* type-name form: the parser built the type; pointer chains are
       adopted by the unit exactly once */
    operand = node->operand_type;
    if (operand && adopt_decl_type(checker->unit, operand) != 0) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
  }

  if (!operand) {
    fail_node(checker, node, "cannot resolve the operand of 'sizeof'");
    return NULL;
  }
  if (type_isvoid(operand)) {
    fail_node(checker, node, "invalid application of 'sizeof' to void type");
    return NULL;
  }
  if (type_isfunc(operand)) {
    fail_node(checker, node,
              "invalid application of 'sizeof' to a function type");
    return NULL;
  }

  node->type = pred_ulong;
  return pred_ulong;
}

static Type *check_postfix(Checker *checker, Node *node) {
  const char *op =
      (node->e.op && node->e.op->spelling) ? node->e.op->spelling : "?";
  Type *operand = check_expr(checker, node->e.lhs);

  if (checker->failed)
    return NULL;

  if (strcmp(op, "++") != 0 && strcmp(op, "--") != 0) {
    fail_token(
        checker, node->e.op,
        "unsupported postfix operator '%s': this slice checks int expressions "
        "only (unsupported is not invalid C)",
        op);
    return NULL;
  }

  if (!operand || (!TYPE_IS_INTEGER(operand) && !TYPE_IS_FLOATING(operand) &&
                   !(operand->kind & TYPE_POINTER))) {
    fail_token(checker, node->e.op,
               "unsupported operand for postfix '%s': this slice checks int "
               "expressions only (unsupported is not invalid C)",
               op);
    return NULL;
  }

  if (!is_modifiable(checker, node->e.lhs)) {
    fail_token(checker, node_token(node->e.lhs),
               "operand of postfix '%s' is not a modifiable lvalue", op);
    return NULL;
  }

  node->sem_op = unary_opname(op);
  node->type = operand;
  node->op_type = TYPE_IS_INTEGER(operand) ? promote_integer(operand) : operand;
  return operand;
}

static Type *check_assign(Checker *checker, Node *node) {
  const char *op =
      (node->e.op && node->e.op->spelling) ? node->e.op->spelling : "=";
  Node *lhs = node->e.lhs;
  Type *ltype = check_expr(checker, lhs);
  Type *rtype;

  if (checker->failed)
    return NULL;

  if (!is_modifiable(checker, lhs)) {
    fail_token(checker, node_token(lhs),
               "assignment to an expression that is not a modifiable lvalue");
    return NULL;
  }

  rtype = check_expr(checker, node->e.rhs);
  if (checker->failed)
    return NULL;
  rtype = decay_array_type(checker, rtype);
  if (!rtype) {
    fail_node(checker, node, "out of memory");
    return NULL;
  }

  int same_aggregate = ltype && rtype &&
                       (ltype->kind & (TYPE_STRUCT | TYPE_UNION)) &&
                       ltype->kind == rtype->kind && type_iseq(ltype, rtype);

  int ptr_add_assign = ltype && rtype &&
                       (strcmp(op, "+=") == 0 || strcmp(op, "-=") == 0) &&
                       (ltype->kind & TYPE_POINTER) && TYPE_IS_INTEGER(rtype);

  /* plain assignment also moves a pointer value between identical pointer
   * types and converts a null pointer constant or 'void *' (6.5.16.1p1);
   * compound operators stay in the integer slice except pointer +=/-= */
  if (!ltype || !rtype ||
      (!same_aggregate && !ptr_add_assign &&
       !((TYPE_IS_INTEGER(ltype) || TYPE_IS_FLOATING(ltype)) &&
         (TYPE_IS_INTEGER(rtype) || TYPE_IS_FLOATING(rtype))) &&
       !(strcmp(op, "=") == 0 && (ltype->kind & TYPE_POINTER) &&
         ((rtype->kind & TYPE_POINTER) || is_null_ptr_const(node->e.rhs))))) {
    fail_token(
        checker, node->e.op,
        "unsupported operand for '%s': this slice checks int expressions only "
        "(unsupported is not invalid C)",
        op);
    return NULL;
  }

  if (!same_aggregate && !ptr_add_assign &&
      !type_assignable(ltype, rtype, node->e.rhs)) {
    char message[256];
    const Token *target = node->e.lhs ? node_token(node->e.lhs) : NULL;
    snprintf(message, sizeof message,
             "incompatible type '%s' in an assignment to '%s'",
             type_name(rtype), type_name(ltype));
    if (target &&
        (node->e.lhs->kind == NODE_IDENT || node->e.lhs->kind == NODE_ACCESS)) {
      size_t used = strlen(message);
      if (used < sizeof message)
        snprintf(message + used, sizeof message - used, "; target is '%s'",
                 token_text(target));
    }
    fail_token(checker, node_token(node->e.rhs), "%s", message);
    return NULL;
  }

  node->sem_op = assign_opname(op);
  node->type = ltype;
  if (strcmp(op, "=") == 0) {
    if (!same_aggregate)
      annotate_value(node->e.rhs, ltype);
    node->op_type = ltype;
  } else if (ptr_add_assign) {
    annotate_value(node->e.rhs, pred_long);
    node->op_type = pred_long;
  } else if (same_aggregate) {
    node->op_type = ltype;
  } else {
    Type *lprom = promote_for_op(ltype);
    Type *rprom = promote_for_op(rtype);
    Type *op_type;
    if (strcmp(op, "<<=") == 0 || strcmp(op, ">>=") == 0)
      op_type = lprom;
    else
      op_type = type_conv(lprom, rprom);
    annotate_value(node->e.rhs, op_type);
    node->op_type = op_type;
  }
  return ltype;
}

static Type *check_ternary(Checker *checker, Node *node) {
  Type *cond = check_expr(checker, node->c.cond);
  Type *then_type;
  Type *else_type;

  if (checker->failed)
    return NULL;

  if (!cond || (!TYPE_IS_INTEGER(cond) && !TYPE_IS_FLOATING(cond) &&
                !(cond->kind & TYPE_POINTER))) {
    fail_token(
        checker, node_token(node->c.cond),
        "unsupported condition type: this slice checks int expressions only "
        "(unsupported is not invalid C)");
    return NULL;
  }

  then_type = check_expr(checker, node->c.ifnode);
  if (checker->failed)
    return NULL;

  else_type = check_expr(checker, node->c.elnode);
  if (checker->failed)
    return NULL;
  then_type = decay_array_type(checker, then_type);
  else_type = decay_array_type(checker, else_type);
  if (!then_type || !else_type) {
    fail_node(checker, node, "out of memory");
    return NULL;
  }

  if (!then_type || !else_type) {
    fail_token(
        checker, node_token(node),
        "unsupported operand type in a conditional expression: this slice "
        "checks int expressions only (unsupported is not invalid C)");
    return NULL;
  }
  annotate_truth(node->c.cond);
  if ((then_type->kind & TYPE_VOID) && (else_type->kind & TYPE_VOID)) {
    node->type = pred_void;
    return pred_void;
  }
  if ((TYPE_IS_INTEGER(then_type) || TYPE_IS_FLOATING(then_type)) &&
      (TYPE_IS_INTEGER(else_type) || TYPE_IS_FLOATING(else_type))) {
    node->type = type_conv(then_type, else_type);
    annotate_value(node->c.ifnode, node->type);
    annotate_value(node->c.elnode, node->type);
    return node->type;
  }
  if ((then_type->kind & TYPE_POINTER) &&
      ((else_type->kind & TYPE_POINTER) || is_null_ptr_const(node->c.elnode))) {
    node->type = then_type;
    annotate_value(node->c.ifnode, node->type);
    annotate_value(node->c.elnode, node->type);
    return node->type;
  }
  if ((else_type->kind & TYPE_POINTER) && is_null_ptr_const(node->c.ifnode)) {
    node->type = else_type;
    annotate_value(node->c.ifnode, node->type);
    annotate_value(node->c.elnode, node->type);
    return node->type;
  }
  if ((then_type->kind & (TYPE_STRUCT | TYPE_UNION)) &&
      then_type->kind == else_type->kind && type_iseq(then_type, else_type)) {
    node->type = then_type;
    return node->type;
  }
  fail_token(checker, node_token(node),
             "unsupported operand type in a conditional expression: this slice "
             "checks int expressions only (unsupported is not invalid C)");
  return NULL;
}

static Type *check_string(Checker *checker, Node *node) {
  Type *elem = pred_char;
  if (node->v.value && node->v.value->spelling &&
      node->v.value->spelling[0] == 'L' && node->v.value->spelling[1] == '"')
    elem = pred_int;
  Type *type = type_ptrto(elem);

  if (!type) {
    fail_node(checker, node, "out of memory");
    return NULL;
  }
  if (unit_own_type(checker->unit, type) != 0) {
    type_free(type);
    fail_node(checker, node, "out of memory");
    return NULL;
  }
  node->type = type;
  node->sem_op = "string";
  return type;
}

static Type *check_call(Checker *checker, Node *node) {
  Type *callee = check_expr(checker, node->f.name);
  const char *callee_name = callable_name(node->f.name);
  Node *arg;
  int count = 0;

  if (checker->failed)
    return NULL;
  if (callee && (callee->kind & TYPE_POINTER) && callee->ty_ptr &&
      (callee->ty_ptr->kind & TYPE_FUNCTION))
    callee = callee->ty_ptr;
  if (!callee || !(callee->kind & TYPE_FUNCTION)) {
    if (callee_name)
      fail_node(checker, node,
                "called object is not a function ('%s' has type '%s')",
                callee_name, callee ? type_name(callee) : "void");
    else
      fail_node(checker, node, "called object is not a function (type is '%s')",
                callee ? type_name(callee) : "void");
    return NULL;
  }
  for (arg = node->f.args; arg; arg = arg->next) {
    Type *at = check_expr(checker, arg);
    if (checker->failed)
      return NULL;
    at = decay_array_type(checker, at);
    if (!at) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
    if (callee->ty_func.has_prototype) {
      if (count >= callee->param_count) {
        if (!callee->ty_func.is_variadic) {
          int actual = argument_count(node->f.args);
          if (callee_name)
            fail_node(checker, node,
                      "too many arguments in function call to '%s': "
                      "expected %d, got %d",
                      callee_name, callee->param_count, actual);
          else
            fail_node(
                checker, node,
                "too many arguments in function call: expected %d, got %d",
                callee->param_count, actual);
          return NULL;
        }
        if (!TYPE_IS_INTEGER(at) && !(at->kind & TYPE_POINTER) &&
            !TYPE_IS_FLOATING(at)) {
          fail_token(checker, node_token(arg),
                     "unsupported variadic argument type '%s'", type_name(at));
          return NULL;
        }
      } else if (!type_assignable(callee->param_types[count], at, arg)) {
        if (callee_name)
          fail_token(checker, node_token(arg),
                     "incompatible argument type '%s' for parameter '%s' "
                     "(argument %d of call to '%s')",
                     at ? type_name(at) : "void",
                     type_name(callee->param_types[count]), count + 1,
                     callee_name);
        else
          fail_token(checker, node_token(arg),
                     "incompatible argument type '%s' for parameter '%s' "
                     "(argument %d)",
                     at ? type_name(at) : "void",
                     type_name(callee->param_types[count]), count + 1);
        return NULL;
      }
    } else if (!at || (!TYPE_IS_INTEGER(at) && !(at->kind & TYPE_POINTER))) {
      fail_token(checker, node_token(arg),
                 "unsupported argument type '%s' in call without a prototype",
                 type_name(at));
      return NULL;
    }
    if (callee->ty_func.has_prototype && count < callee->param_count) {
      Type *pt = callee->param_types[count];
      if (!is_aggregate_sem(pt))
        annotate_value(arg, pt);
    } else {
      Type *target = at;
      if (TYPE_IS_FLOATING(at))
        target = at->size <= 4 ? pred_double : at;
      else if (TYPE_IS_INTEGER(at))
        target = promote_integer(at);
      annotate_value(arg, target);
    }
    count++;
  }
  if (callee->ty_func.has_prototype &&
      (callee->ty_func.is_variadic ? count < callee->param_count
                                   : count != callee->param_count)) {
    if (callee_name)
      fail_node(
          checker, node,
          "too few arguments in function call to '%s': expected %d, got %d",
          callee_name, callee->param_count, count);
    else
      fail_node(checker, node,
                "too few arguments in function call: expected %d, got %d",
                callee->param_count, count);
    return NULL;
  }
  node->type = callee->ty_func.rtype;
  node->symbol = node->f.name->symbol;
  node->sem_op = "call";
  return node->type;
}

static Field *find_aggregate_field(Type *comp, const Token *member) {
  Field *f;
  if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION)) || !member)
    return NULL;
  for (f = comp->ty_comp.fields; f; f = f->next) {
    if (f->name && member->spelling && f->name->spelling &&
        strcmp(f->name->spelling, member->spelling) == 0)
      return f;
    if (!f->name && f->type && (f->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
      Field *sub = find_aggregate_field(f->type, member);
      if (sub)
        return sub;
    }
  }
  return NULL;
}

static Type *apply_initializer_designators(Checker *checker, Node *des,
                                           Type *elem_type) {
  while (des) {
    if (des->kind == NODE_ACCESS) {
      Type *agg = elem_type;
      while (agg && (agg->kind & TYPE_ARRAY) && agg->ty_array.atype)
        agg = agg->ty_array.atype;
      if (agg && (agg->kind & (TYPE_STRUCT | TYPE_UNION))) {
        Field *found = find_aggregate_field(agg, des->access.member);
        if (!found) {
          char message[256];
          char suggestion[128];
          int best_distance = 1000;
          suggestion[0] = '\0';
          suggest_field_name(agg, token_text(des->access.member), suggestion,
                             sizeof suggestion, &best_distance);
          snprintf(message, sizeof message,
                   "no member named '%s' in initializer",
                   token_text(des->access.member));
          append_suggestion(message, sizeof message, suggestion);
          fail_token(checker, des->access.member, "%s", message);
          return NULL;
        }
        elem_type = found->type;
      } else {
        fail_node(checker, des,
                  "member designator in non-aggregate initializer");
        return NULL;
      }
    } else if (des->kind == NODE_SUBSCRIPT) {
      Type *idx = check_expr(checker, des->e.lhs);
      if (checker->failed)
        return NULL;
      if (!idx || !TYPE_IS_INTEGER(idx)) {
        fail_node(checker, des, "array designator is not an integer");
        return NULL;
      }
      if (elem_type && (elem_type->kind & TYPE_ARRAY))
        elem_type = elem_type->ty_array.atype;
      else if (elem_type && (elem_type->kind & TYPE_POINTER))
        elem_type = elem_type->ty_ptr;
      else {
        fail_node(checker, des, "array designator in non-array initializer");
        return NULL;
      }
    }
    des = des->next;
  }
  return elem_type;
}

static int field_is_unnamed_bitfield(const Field *f) {
  return f && !f->name && f->type &&
         !(f->type->kind & (TYPE_STRUCT | TYPE_UNION));
}

static Field *first_initializable_field(Field *f) {
  while (field_is_unnamed_bitfield(f))
    f = f->next;
  return f;
}

static Type *initializer_scalar_type(Type *type) {
  while (type && is_aggregate_sem(type)) {
    if (type->kind & TYPE_ARRAY) {
      type = type->ty_array.atype;
    } else if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
      Field *first = first_initializable_field(type->ty_comp.fields);
      if (!first)
        return NULL;
      type = first->type;
    } else {
      return NULL;
    }
  }
  return type;
}

static void annotate_initializer_value(Node *value, Type *target) {
  if (!target)
    return;
  if ((target->kind & TYPE_ARRAY) && value->kind == NODE_STRING)
    return;
  if (is_aggregate_sem(target)) {
    Type *vt = value->type;
    if (vt && (vt->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION)))
      return;
    {
      Type *scalar = initializer_scalar_type(target);
      if (scalar)
        annotate_value(value, scalar);
    }
    return;
  }
  annotate_value(value, target);
}

static Type *check_initializer(Checker *checker, Node *node, Type *target) {
  Node *elt;
  Field *field_cursor = NULL;

  if (!node || node->kind != NODE_INITIALIZER)
    return target;
  if (target && (target->kind & (TYPE_STRUCT | TYPE_UNION)))
    field_cursor = first_initializable_field(target->ty_comp.fields);
  for (elt = node->init.elements; elt; elt = elt->next) {
    Type *elem_type = target;
    Node *des = elt->init.designators;
    if (target && (target->kind & TYPE_ARRAY)) {
      Type *elem = target->ty_array.atype;
      elem_type = elem;
      if (des) {
        if (des->kind == NODE_SUBSCRIPT) {
          Type *idx = check_expr(checker, des->e.lhs);
          if (checker->failed)
            return NULL;
          if (!idx || !TYPE_IS_INTEGER(idx)) {
            fail_node(checker, des, "array designator is not an integer");
            return NULL;
          }
          if (des->next) {
            elem_type = apply_initializer_designators(checker, des->next, elem);
            if (!elem_type)
              return NULL;
          }
        } else {
          elem_type = apply_initializer_designators(checker, des, target);
          if (!elem_type)
            return NULL;
        }
      }
    } else if (target && (target->kind & (TYPE_STRUCT | TYPE_UNION))) {
      if (des) {
        elem_type = apply_initializer_designators(checker, des, target);
        if (!elem_type)
          return NULL;
      } else {
        Field *f = field_cursor;
        if (f) {
          elem_type = f->type;
          field_cursor = (target->kind & TYPE_UNION)
                             ? NULL
                             : first_initializable_field(f->next);
        } else {
          elem_type = NULL;
        }
      }
    } else if (des) {
      elem_type = apply_initializer_designators(checker, des, elem_type);
      if (!elem_type)
        return NULL;
    }
    if (!elt->init.value)
      continue;
    if (elt->init.value->kind == NODE_INITIALIZER &&
        elt->init.value->type == NULL) {
      if (!check_initializer(checker, elt->init.value, elem_type))
        return NULL;
    } else {
      Type *vt = check_expr(checker, elt->init.value);
      if (checker->failed)
        return NULL;
      (void)vt;
      annotate_initializer_value(elt->init.value, elem_type);
    }
  }
  return target;
}

static Type *check_atomic_builtin(Checker *checker, Node *node,
                                  const char *op) {
  Type *first = NULL;
  Type *second = NULL;
  Type *third = NULL;
  Type *argt;
  Type *vt;
  Node *arg;
  Node *args[16];
  int count = 0;

  for (size_t k = 0; k < sizeof args / sizeof args[0]; k++)
    args[k] = NULL;
  for (arg = node->f.args; arg; arg = arg->next) {
    argt = check_expr(checker, arg);
    if (checker->failed)
      return NULL;
    if (!argt)
      return NULL;
    argt = decay_array_type(checker, argt);
    if (!argt) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
    if (count < (int)(sizeof args / sizeof args[0]))
      args[count] = arg;
    if (count == 0)
      first = argt;
    else if (count == 1)
      second = argt;
    else if (count == 2)
      third = argt;
    count++;
  }
  (void)second;
  (void)third;
  if (!strcmp(op, "thread_fence") || !strcmp(op, "signal_fence")) {
    if (count > 1) {
      fail_node(checker, node, "atomic fence takes at most one operand");
      return NULL;
    }
    if (count == 1)
      annotate_value(args[0], pred_int);
    node->type = pred_void;
    node->sem_op = "qcc_atomic";
    return node->type;
  }
  if (count < 1) {
    fail_node(checker, node, "atomic builtin requires an operand");
    return NULL;
  }
  if (!first || !(first->kind & TYPE_POINTER) || !first->ty_ptr) {
    fail_node(checker, node, "atomic builtin requires a pointer operand");
    return NULL;
  }
  vt = first->ty_ptr;
  if (!(TYPE_IS_INTEGER(vt) || (vt->kind & TYPE_ENUM) ||
        vt->kind == TYPE_BOOL || (vt->kind & TYPE_POINTER))) {
    fail_node(checker, node, "unsupported atomic operand type '%s'",
              type_name(vt));
    return NULL;
  }
  if (!strcmp(op, "is_lock_free")) {
    if (count != 1) {
      fail_node(checker, node, "atomic_is_lock_free takes one operand");
      return NULL;
    }
  } else if (!strcmp(op, "load") || !strcmp(op, "flag_test_and_set") ||
             !strcmp(op, "flag_clear")) {
    if (count != 1 && count != 2) {
      fail_node(checker, node, "atomic builtin takes one or two operands");
      return NULL;
    }
  } else if (!strcmp(op, "store") || !strcmp(op, "exchange") ||
             !strncmp(op, "fetch_", 6)) {
    if (count != 2 && count != 3) {
      fail_node(checker, node, "atomic builtin takes two or three operands");
      return NULL;
    }
  } else if (!strcmp(op, "compare_exchange")) {
    if (count != 3 && count != 5) {
      fail_node(checker, node,
                "atomic compare-exchange takes three or five operands");
      return NULL;
    }
  } else {
    fail_node(checker, node, "unknown atomic builtin");
    return NULL;
  }
  if (!strcmp(op, "load") || !strcmp(op, "flag_test_and_set") ||
      !strcmp(op, "flag_clear")) {
    if (count == 2)
      annotate_value(args[1], pred_int);
  } else if (!strcmp(op, "store")) {
    annotate_value(args[1], vt);
    if (count == 3)
      annotate_value(args[2], pred_int);
  } else if (!strcmp(op, "exchange") || !strncmp(op, "fetch_", 6)) {
    annotate_value(args[1], vt);
    if (count == 3)
      annotate_value(args[2], pred_int);
  } else if (!strcmp(op, "compare_exchange")) {
    annotate_value(args[2], vt);
    annotate_value(args[3], pred_int);
    if (count == 5)
      annotate_value(args[4], pred_int);
  }
  if (!strcmp(op, "load") || !strcmp(op, "exchange") ||
      !strncmp(op, "fetch_", 6)) {
    node->type = vt;
  } else if (!strcmp(op, "store") || !strcmp(op, "flag_clear")) {
    node->type = pred_void;
  } else {
    node->type = pred_int;
  }
  node->sem_op = "qcc_atomic";
  return node->type;
}

static Type *check_expr(Checker *checker, Node *node) {
  if (!node || checker->failed)
    return NULL;

  switch (node->kind) {
  case NODE_IDENT: {
    const Token *name = node->ident.name;
    Symbol *symbol =
        name ? scope_lookup(checker->table->current, (Token *)name) : NULL;

    if (name && name->spelling && !strcmp(name->spelling, "__func__") &&
        checker->function_name) {
      Type *type = type_ptrto(pred_char);
      if (!type) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      if (unit_own_type(checker->unit, type) != 0) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      node->type = type;
      node->sem_op = "func";
      return type;
    }

    if (!symbol && name && name->spelling &&
        (strncmp(name->spelling, "__builtin_va_", 13) == 0 ||
         strncmp(name->spelling, "__qcc_atomic_", 13) == 0)) {
      Type *ft = type_func(pred_void, NULL, 0, 0);
      if (!ft) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      if (adopt_decl_type(checker->unit, ft) != 0) {
        type_free(ft);
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      node->type = ft;
      node->sem_op = "builtin";
      node->sem_flags |= SEM_DESIGNATOR;
      return ft;
    }
    if (!symbol) {
      char message[256];
      char suggestion[128];
      snprintf(message, sizeof message, "undeclared identifier '%s'",
               token_text(name));
      if (suggest_scope_name(checker->table->current, token_text(name),
                             suggestion, sizeof suggestion))
        append_suggestion(message, sizeof message, suggestion);
      fail_token(checker, name, "%s", message);
      return NULL;
    }

    node->symbol = symbol;
    node->binding_id = symbol->id;
    node->type = symbol->type;
    if (symbol->is_enum_const) {
      node->type = pred_int;
      node->sem_op = "enum_const";
    } else if (symbol->kind == SYMBOL_FUNCTION) {
      node->sem_flags |= SEM_DESIGNATOR;
    }
    return node->type;
  }
  case NODE_CONST:
    return check_constant(checker, node);
  case NODE_STRING:
    return check_string(checker, node);
  case NODE_BINARY:
    return check_binary(checker, node);
  case NODE_UNARY:
    return check_unary(checker, node);
  case NODE_POSTFIX:
    return check_postfix(checker, node);
  case NODE_ASSIGN:
    return check_assign(checker, node);
  case NODE_TERNARY:
    return check_ternary(checker, node);
  case NODE_CALL: {
    Node *callee = node->f.name;
    if (callee && callee->kind == NODE_IDENT && callee->ident.name &&
        callee->ident.name->spelling &&
        (!strcmp(callee->ident.name->spelling, "__builtin_expect") ||
         !strcmp(callee->ident.name->spelling, "__builtin_constant_p"))) {
      int is_expect = !strcmp(callee->ident.name->spelling, "__builtin_expect");
      Node *a = node->f.args;
      Node *b = a ? a->next : NULL;
      if ((is_expect && (!a || !b || b->next)) ||
          (!is_expect && (!a || a->next))) {
        fail_node(checker, node, is_expect
                                ? "builtin_expect expects 2 arguments"
                                : "builtin_constant_p expects 1 argument");
        return NULL;
      }
      Type *ta = check_expr(checker, a);
      if (checker->failed)
        return NULL;
      if (is_expect) {
        Type *tb = check_expr(checker, b);
        if (checker->failed)
          return NULL;
        if (!TYPE_IS_INTEGER(ta) || !TYPE_IS_INTEGER(tb)) {
          fail_node(checker, node, "builtin_expect requires integer arguments");
          return NULL;
        }
        annotate_value(a, pred_long);
        annotate_value(b, pred_long);
        node->type = pred_long;
        node->sem_op = "builtin_expect";
        return pred_long;
      }
      (void)ta;
      node->type = pred_int;
      node->sem_op = "builtin_constant_p";
      return pred_int;
    }
    if (callee && callee->kind == NODE_IDENT && callee->ident.name &&
        callee->ident.name->spelling &&
        strncmp(callee->ident.name->spelling, "__qcc_atomic_", 13) == 0) {
      return check_atomic_builtin(checker, node,
                                  callee->ident.name->spelling + 13);
    }
    if (callee && callee->kind == NODE_IDENT && callee->ident.name &&
        callee->ident.name->spelling &&
        strcmp(callee->ident.name->spelling, "__builtin_va_arg") == 0) {
      Type *target = node->operand_type;
      Type *ap;
      if (!node->f.args || node->f.args->next) {
        fail_node(checker, node, "va_arg expects a va_list and a type");
        return NULL;
      }
      if (!target) {
        fail_node(checker, node, "cannot resolve va_arg type");
        return NULL;
      }
      if (adopt_decl_type(checker->unit, target) != 0) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      if (!base_type_supported(target) ||
          (target->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION))) {
        fail_node(checker, node, "unsupported va_arg type '%s'",
                  type_name(target));
        return NULL;
      }
      ap = check_expr(checker, node->f.args);
      if (checker->failed)
        return NULL;
      if (!ap) {
        fail_node(checker, node, "invalid va_list operand to va_arg");
        return NULL;
      }
      node->type = target;
      node->sem_op = "va_arg";
      return target;
    }
    return check_call(checker, node);
  }
  case NODE_SUBSCRIPT: {
    Type *arr = check_expr(checker, node->e.lhs);
    Type *idx;
    Type *elem = NULL;
    if (checker->failed)
      return NULL;
    idx = check_expr(checker, node->e.rhs);
    if (checker->failed)
      return NULL;
    if (!arr || !idx) {
      fail_node(checker, node, "invalid array subscript operands");
      return NULL;
    }
    if (!TYPE_IS_INTEGER(idx)) {
      fail_node(checker, node->e.rhs, "array subscript is not an integer");
      return NULL;
    }
    if (arr->kind & TYPE_ARRAY)
      elem = arr->ty_array.atype;
    else if (arr->kind & TYPE_POINTER)
      elem = arr->ty_ptr;
    else {
      fail_node(checker, node,
                "subscripted value is neither array nor pointer");
      return NULL;
    }
    if (!elem) {
      fail_node(checker, node, "invalid array element type");
      return NULL;
    }
    node->sem_op = "subscript";
    node->type = elem;
    node->sem_flags |= SEM_LVALUE;
    annotate_value(node->e.rhs, promote_integer(idx));
    return elem;
  }
  case NODE_INITIALIZER: {
    Type *target = node->type;
    if (!target) {
      fail_node(checker, node, "invalid initializer expression");
      return NULL;
    }
    if (adopt_decl_type(checker->unit, target) != 0) {
      fail_node(checker, node, "out of memory while adopting initializer type");
      return NULL;
    }
    if (!base_type_supported(target)) {
      fail_node(checker, node, "unsupported initializer type '%s'",
                type_name(target));
      return NULL;
    }
    if (!check_initializer(checker, node, target))
      return NULL;
    node->sem_op = "compound_literal";
    node->sem_flags |= SEM_LVALUE;
    return target;
  }
  case NODE_ACCESS: {
    Type *obj = check_expr(checker, node->access.object);
    Type *comp;
    Field *field;
    int arrow;
    if (checker->failed)
      return NULL;
    if (!obj) {
      fail_node(checker, node, "invalid member access object");
      return NULL;
    }
    arrow = node->access.op && node->access.op->spelling &&
            strcmp(node->access.op->spelling, "->") == 0;
    if (arrow) {
      obj = decay_array_type(checker, obj);
      if (!obj) {
        fail_node(checker, node, "out of memory");
        return NULL;
      }
      if (!(obj->kind & TYPE_POINTER) || !obj->ty_ptr) {
        fail_node(checker, node->access.object,
                  "member access '->' requires a pointer to struct or union");
        return NULL;
      }
      comp = obj->ty_ptr;
    } else {
      comp = obj;
    }
    if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION))) {
      fail_node(checker, node, "member access requires a struct or union type");
      return NULL;
    }
    field = find_aggregate_field(comp, node->access.member);
    if (!field) {
      char message[256];
      char suggestion[128];
      int best_distance = 1000;
      suggestion[0] = '\0';
      suggest_field_name(comp, token_text(node->access.member), suggestion,
                         sizeof suggestion, &best_distance);
      snprintf(message, sizeof message, "no member named '%s' in '%s'",
               token_text(node->access.member), type_name(comp));
      append_suggestion(message, sizeof message, suggestion);
      fail_token(checker, node->access.member, "%s", message);
      return NULL;
    }
    node->sem_op = arrow ? "arrow" : "member";
    node->type = field->type;
    if (arrow || (node->access.object &&
                  (node->access.object->kind == NODE_IDENT ||
                   node->access.object->kind == NODE_ACCESS ||
                   node->access.object->kind == NODE_SUBSCRIPT ||
                   (node->access.object->sem_flags & SEM_LVALUE))))
      node->sem_flags |= SEM_LVALUE;
    return field->type;
  }
  case NODE_SIZEOF:
    return check_sizeof(checker, node);
  case NODE_TYPECAST: {
    Type *target = node->type;
    Type *source;
    if (!target) {
      fail_node(checker, node, "cannot resolve the cast type");
      return NULL;
    }
    if (adopt_decl_type(checker->unit, target) != 0) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
    if (!base_type_supported(target) && !(target->kind & TYPE_VOID)) {
      fail_node(checker, node, "unsupported cast type '%s' in this slice",
                type_name(target));
      return NULL;
    }
    source = check_expr(checker, node->e.lhs);
    if (checker->failed)
      return NULL;
    source = decay_array_type(checker, source);
    if (!source) {
      fail_node(checker, node, "out of memory");
      return NULL;
    }
    if (!source ||
        (!(target->kind & TYPE_VOID) &&
         !(((TYPE_IS_INTEGER(target) || TYPE_IS_FLOATING(target)) &&
            (TYPE_IS_INTEGER(source) || TYPE_IS_FLOATING(source))) ||
           ((target->kind & TYPE_POINTER) && (source->kind & TYPE_POINTER)) ||
           ((target->kind & TYPE_POINTER) && TYPE_IS_INTEGER(source)) ||
           (TYPE_IS_INTEGER(target) && (source->kind & TYPE_POINTER))))) {
      fail_node(checker, node, "unsupported cast from '%s' to '%s'",
                source ? type_name(source) : "void", type_name(target));
      return NULL;
    }
    node->type = target;
    node->sem_op = "cast";
    annotate_value(node->e.lhs, target);
    return target;
  }
  default:
    fail_node(checker, node,
              "unsupported expression: this slice checks int declarations and "
              "expressions only (unsupported is not invalid C)");
    return NULL;
  }
}

/* --- declarations ------------------------------------------------------ */

static int collect_param_types(Checker *checker, Node *params,
                               Type ***out_types, int *out_count) {
  Node *param;
  Type **types;
  int count = 0;
  int i = 0;

  for (param = params; param; param = param->next) {
    Type *spec_type;

    if (param->kind != NODE_OBJECT) {
      fail_node(
          checker, param,
          "unsupported parameter declaration: this slice checks int parameters "
          "only (unsupported is not invalid C)");
      return 0;
    }

    /* the parser records the derived specifier type on the parameter */
    spec_type = param->type;
    if (!spec_type) {
      fail_node(checker, param, "cannot resolve the type of a parameter");
      return 0;
    }
    if (!TYPE_IS_INTEGER(spec_type)) {
      fail_node(
          checker, param,
          "unsupported parameter type '%s': this slice checks int parameters "
          "only (unsupported is not invalid C)",
          type_name(spec_type));
      return 0;
    }
    count++;
  }

  if (count == 0) {
    *out_types = NULL;
    *out_count = 0;
    return 1;
  }

  types = (Type **)calloc((size_t)count, sizeof(Type *));
  if (!types) {
    fail_node(checker, params, "out of memory");
    return 0;
  }

  for (param = params; param; param = param->next)
    types[i++] = param->type;

  *out_types = types;
  *out_count = count;
  return 1;
}

/*
 * Bind a name in the current scope.  'storage' is 0 for no storage class,
 * 1 for 'static' and 2 for 'extern'.
 *
 * At file scope a redeclaration is legal as long as the types are compatible
 * (6.2.2): an 'extern' redeclaration follows the prior linkage, while mixing
 * 'static' with non-static declarations of the same name is an error.
 * Tentative definitions merge into one binding and a second definition is
 * an error.  In a block scope a second declaration of the same name is a
 * redeclaration, except for a compatible function declaration and except
 * that 'extern' resolves against the prior visible declaration (6.2.2p4).
 */
static Symbol *declare_binding(Checker *checker, const Token *name, Type *type,
                               int kind, int is_parameter, int has_definition,
                               int storage) {
  Scope *scope = checker->table->current;
  int file_scope = (scope == checker->table->global);
  Symbol *existing = scope_lookup_local(scope, (Token *)name);
  Symbol *symbol;

  if (existing) {
    int compatible;

    if (file_scope) {
      /* 6.2.2: an 'extern' redeclaration keeps the prior linkage, so it is
       * accepted after 'static'; a second 'static' keeps the internal
       * linkage.  A function declared without a storage class behaves as
       * 'extern' (6.2.2p5), while a plain object is a tentative definition
       * with external linkage and conflicts with the prior internal one. */
      if (storage == 0 && kind == SYMBOL_OBJECT &&
          existing->linkage == SYMBOL_LINKAGE_INTERNAL) {
        fail_token(checker, name,
                   "non-static declaration of '%s' follows static declaration",
                   token_text(name));
        note_previous_declaration(checker, existing);
        return NULL;
      }
      if (storage == 1 && existing->linkage != SYMBOL_LINKAGE_INTERNAL) {
        fail_token(checker, name,
                   "static declaration of '%s' follows non-static declaration",
                   token_text(name));
        note_previous_declaration(checker, existing);
        return NULL;
      }
      compatible = types_compatible(existing, type);
      if (existing->kind != kind || !compatible) {
        fail_token(checker, name, "conflicting types for '%s'",
                   token_text(name));
        note_previous_declaration(checker, existing);
        return NULL;
      }
      if (compatible == 2) {
        /* adopt the composite prototype: the old type stays unit-owned */
        existing->type = type;
      }
      if (has_definition && existing->defined) {
        fail_token(checker, name, "redefinition of '%s'", token_text(name));
        note_previous_declaration(checker, existing);
        return NULL;
      }
      if (has_definition) {
        existing->defined = true;
        existing->tentative = false;
      }
      return existing;
    }

    if (existing->kind == SYMBOL_FUNCTION && kind == SYMBOL_FUNCTION &&
        !has_definition) {
      compatible = types_compatible(existing, type);
      if (compatible) {
        if (compatible == 2)
          existing->type = type;
        return existing;
      }
    }

    /* 6.2.2p4: a block-scope 'extern' has the linkage of a prior visible
     * declaration of the same identifier, so repeated compatible 'extern'
     * declarations in one scope refer to that same binding. */
    if (storage == 2 && existing->linkage != SYMBOL_LINKAGE_NONE) {
      compatible = types_compatible(existing, type);
      if (existing->kind != kind || !compatible) {
        fail_token(checker, name, "conflicting types for '%s'",
                   token_text(name));
        note_previous_declaration(checker, existing);
        return NULL;
      }
      if (compatible == 2)
        existing->type = type;
      return existing;
    }

    fail_token(checker, name, "redeclaration of '%s' in the same scope",
               token_text(name));
    note_previous_declaration(checker, existing);
    return NULL;
  }

  if (!file_scope && storage == 2) {
    /* 6.2.2p4: resolve a block-scope 'extern' against the enclosing
     * declarations and reuse the compatible binding; without one it is a
     * fresh external binding (6.2.2p5). The outer binding's identity
     * (kind, linkage, composite type, id) is mirrored into a new binding
     * installed in the current scope, so a later declaration of the same
     * name in this scope resolves against it (6.7p3) instead of sailing
     * past the local lookup. */
    Symbol *outer = scope_lookup(scope, (Token *)name);

    if (outer && outer->linkage != SYMBOL_LINKAGE_NONE) {
      Symbol *mirror;
      int compatible = types_compatible(outer, type);

      if (outer->kind != kind || !compatible) {
        fail_token(checker, name, "conflicting types for '%s'",
                   token_text(name));
        note_previous_declaration(checker, outer);
        return NULL;
      }
      if (compatible == 2)
        outer->type = type;
      mirror = symbol_create(STORE_EXTERN, outer->type, (Token *)name);
      if (!mirror) {
        fail_token(checker, name, "out of memory");
        return NULL;
      }
      mirror->kind = outer->kind;
      mirror->linkage = outer->linkage;
      mirror->duration = SYMBOL_DURATION_STATIC;
      mirror->is_thread_local = outer->is_thread_local;
      mirror->id = outer->id;
      if (symtab_install(checker->table, mirror) < 0) {
        symbol_destroy(mirror);
        fail_token(checker, name, "out of memory");
        return NULL;
      }
      return mirror;
    }
  }

  symbol = symbol_create(storage == 1 ? STORE_STATIC
                                      : ((file_scope || kind == SYMBOL_FUNCTION)
                                             ? STORE_EXTERN
                                             : STORE_AUTO),
                         type, (Token *)name);
  if (!symbol) {
    fail_token(checker, name, "out of memory");
    return NULL;
  }

  symbol->kind = kind;
  if (storage == 1)
    symbol->linkage =
        file_scope ? SYMBOL_LINKAGE_INTERNAL : SYMBOL_LINKAGE_NONE;
  else if (storage == 2)
    symbol->linkage = SYMBOL_LINKAGE_EXTERNAL;
  else
    symbol->linkage = (file_scope || kind == SYMBOL_FUNCTION)
                          ? SYMBOL_LINKAGE_EXTERNAL
                          : SYMBOL_LINKAGE_NONE;
  symbol->duration = (storage != 0 || file_scope || kind == SYMBOL_FUNCTION)
                         ? SYMBOL_DURATION_STATIC
                         : SYMBOL_DURATION_AUTOMATIC;
  symbol->is_parameter = is_parameter ? true : false;
  symbol->defined = has_definition ? true : false;
  symbol->tentative =
      (!has_definition && storage != 2 && file_scope && kind == SYMBOL_OBJECT)
          ? true
          : false;
  symbol->id = checker->next_id++;

  if (symtab_install(checker->table, symbol) < 0) {
    symbol_destroy(symbol);
    fail_token(checker, name, "out of memory");
    return NULL;
  }

  return symbol;
}

static void check_decl(Checker *checker, Node *node, int is_parameter) {
  const Token *name = node->decl.name;
  int is_function =
      (node->kind == NODE_PROTOTYPE || node->kind == NODE_FUNCTION);
  int has_definition;
  Type *spec_type;
  Type *type;
  Symbol *symbol = NULL;
  Node *param;
  int storage = 0;

  if (checker->failed)
    return;

  /* the parser records the derived specifier type on the node */
  spec_type = node->type;
  if (!spec_type) {
    fail_node(checker, node, "cannot resolve the declaration specifier");
    return;
  }

  /* typedef declarations bind a type name for the parser, not an object */
  if (!is_parameter && (node->storage_class & 3) == 3) {
    if (adopt_decl_type(checker->unit, spec_type) != 0) {
      fail_node(checker, node, "out of memory while adopting declaration type");
      return;
    }
    if (!base_type_supported(spec_type) &&
        !(spec_type->kind & (TYPE_VOID | TYPE_FUNCTION))) {
      fail_node(checker, node,
                "unsupported declaration specifier '%s': this slice checks int "
                "declarations only (unsupported is not invalid C)",
                type_name(decl_base_type(spec_type)));
      return;
    }
    node->symbol = NULL;
    node->binding_id = 0;
    return;
  }

  if (is_function) {
    if (type_isfunc(spec_type)) {
      /* the parser built the function type: adopt the whole type tree into
         the unit first so a rejected declaration cannot leak it, then gate
         the return type and the parameter chains on their base types */
      type = spec_type;
      if (adopt_decl_type(checker->unit, type) != 0) {
        fail_node(checker, node, "out of memory");
        return;
      }
      if (!base_type_supported(type->ty_func.rtype) &&
          !(type->ty_func.rtype->kind & TYPE_VOID)) {
        fail_node(
            checker, node,
            "unsupported declaration specifier '%s': this slice checks int "
            "declarations only (unsupported is not invalid C)",
            type_name(decl_base_type(type->ty_func.rtype)));
        return;
      }
      for (param = node->decl.params; param; param = param->next) {
        if (!param->type || !base_type_supported(param->type)) {
          fail_node(checker, param,
                    "unsupported parameter type '%s': this slice checks int "
                    "parameters only (unsupported is not invalid C)",
                    type_name(decl_base_type(param->type)));
          return;
        }
      }
      /* the body checks returns against the return type, not the function */
      spec_type = type->ty_func.rtype;
    } else {
      Type **params = NULL;
      int count = 0;

      if (!collect_param_types(checker, node->decl.params, &params, &count))
        return;

      type = type_func(spec_type, params, count, count > 0);
      free(params);
      if (!type) {
        fail_node(checker, node, "out of memory");
        return;
      }
      if (adopt_decl_type(checker->unit, type) != 0) {
        fail_node(checker, node, "out of memory");
        return;
      }
    }
  } else {
    /* adopt the parser-built chain first so a rejected declaration cannot
       leak it; parameter chains are adopted through the function type that
       references them, never through the parameter node */
    type = spec_type;
    if (!is_parameter && adopt_decl_type(checker->unit, type) != 0) {
      fail_node(checker, node, "out of memory");
      return;
    }
    if (!base_type_supported(spec_type)) {
      fail_node(checker, node,
                "unsupported declaration specifier '%s': this slice checks int "
                "declarations only (unsupported is not invalid C)",
                type_name(decl_base_type(spec_type)));
      return;
    }
  }

  has_definition = (node->kind == NODE_FUNCTION) ||
                   (node->kind == NODE_OBJECT && node->decl.init != NULL);

  /* the binding of a function is visible to its own body, so it is created
     before the parameters of that function */
  if (name) {
    storage = is_parameter ? 0 : (node->storage_class & 3);
    symbol = declare_binding(checker, name, type,
                             is_function ? SYMBOL_FUNCTION : SYMBOL_OBJECT,
                             is_parameter, has_definition, storage);
    if (checker->failed)
      return;
    if (symbol)
      symbol->is_thread_local = (node->storage_class & 4) != 0;
  }

  node->type = type;
  node->symbol = symbol;
  node->binding_id = symbol ? symbol->id : 0;
  if (is_parameter)
    node->sem_flags |= SEM_PARAMETER;
  if (has_definition)
    node->sem_flags |= SEM_DEFINED;
  else if (symbol && symbol->tentative)
    node->sem_flags |= SEM_TENTATIVE;

  if (is_function) {
    /* the parameters share the scope of the function body (6.9.1p9), so the
       body itself does not open a second scope */
    symtab_enter(checker->table);
    for (param = node->decl.params; param; param = param->next)
      check_decl(checker, param, 1);

    if (!checker->failed && node->kind == NODE_FUNCTION) {
      Type *saved = checker->return_type;
      FunctionLabels *saved_function = checker->function;
      const Token *saved_function_name = checker->function_name;
      FunctionLabels *walked;
      Node *body = node->decl.body;

      /* the labels of a body are function-scoped (6.8.1p3): collect them
         with the body and resolve them once the unit is checked */
      walked = (FunctionLabels *)calloc(1, sizeof(*walked));
      if (!walked) {
        fail_node(checker, node, "out of memory");
        symtab_leave(checker->table);
        return;
      }
      walked->next = checker->functions;
      checker->functions = walked;
      checker->function = walked;

      checker->return_type = spec_type;
      checker->function_name = name;
      if (body && body->kind == NODE_BLOCK)
        check_items(checker, body->c.ifnode);
      else if (body)
        check_statement(checker, body);
      checker->return_type = saved;
      checker->function = saved_function;
      checker->function_name = saved_function_name;
    }
    symtab_leave(checker->table);
    return;
  }

  if (node->decl.init) {
    Type *init;
    if (node->decl.init->kind == NODE_INITIALIZER &&
        node->decl.init->type == NULL) {
      if (!check_initializer(checker, node->decl.init, type))
        return;
    } else {
      init = check_expr(checker, node->decl.init);
      if (checker->failed)
        return;
      init = decay_array_type(checker, init);
      if (!init) {
        fail_token(checker, node_token(node->decl.init), "out of memory");
        return;
      }
      if (init && !type_assignable(type, init, node->decl.init) &&
          !(type && (type->kind & TYPE_ARRAY) &&
            node->decl.init->kind == NODE_STRING)) {
        fail_token(checker, node_token(node->decl.init),
                   "incompatible initializer type '%s' for '%s'",
                   type_name(init), token_text(name));
      }
      if (!checker->failed && type && !is_aggregate_sem(type))
        annotate_value(node->decl.init, type);
    }
  }
}

/* --- statements -------------------------------------------------------- */

static int eval_const_not(Checker *checker, const Node *node) {
  fail_node(checker, node, "case label is not an integer constant expression");
  return 0;
}

/*
 * Integer constant expression of a case label (6.8.1p4): a recursive walk
 * over the checked expression tree.  Identifiers, calls and `sizeof` do not
 * fold -- the operand size is never recorded -- and neither does a division
 * or modulo by zero (6.6p3-4), so each is diagnosed as non-constant, at the
 * node that stopped the fold.
 */
static int eval_const_expr(Checker *checker, const Node *node, long long *out) {
  int64_t value;
  const Node *bad = NULL;
  if (!const_eval_int(node, NULL, CONST_STRICT_SHIFTS, &value, &bad))
    return eval_const_not(checker, bad ? bad : node);
  *out = (long long)value;
  return 1;
}

static void check_statement(Checker *checker, Node *node) {
  if (!node || checker->failed)
    return;

  switch (node->kind) {
  case NODE_BLOCK:
    symtab_enter(checker->table);
    check_items(checker, node->c.ifnode);
    symtab_leave(checker->table);
    return;

  case NODE_NULL:
    return;

  case NODE_ASM: {
    AsmStmt *stmt = node->asmstmt;
    if (!stmt) {
      fail_node(checker, node, "invalid inline asm statement");
      return;
    }
    for (size_t k = 0; k < stmt->noutputs; k++) {
      AsmOperand *op = &stmt->outputs[k];
      Type *t = check_expr(checker, op->expr);
      if (checker->failed)
        return;
      if (!is_modifiable(checker, op->expr)) {
        fail_node(checker, op->expr,
                  "inline asm output operand is not an lvalue");
        return;
      }
      if (!t || type_isvoid(t) || (t->kind & TYPE_FUNCTION)) {
        fail_node(checker, op->expr, "unsupported inline asm output type '%s'",
                  type_name(t));
        return;
      }
    }
    for (size_t k = 0; k < stmt->ninputs; k++) {
      AsmOperand *op = &stmt->inputs[k];
      Type *t = check_expr(checker, op->expr);
      if (checker->failed)
        return;
      t = decay_array_type(checker, t);
      if (!t) {
        fail_node(checker, node, "out of memory");
        return;
      }
      if (type_isvoid(t) || (t->kind & TYPE_FUNCTION)) {
        fail_node(checker, op->expr, "unsupported inline asm input type '%s'",
                  type_name(t));
        return;
      }
    }
    node->type = pred_void;
    node->sem_op = "asm";
    return;
  }

  case NODE_EXPR: {
    Type *type = check_expr(checker, node->c.cond);
    if (!checker->failed)
      node->type = type;
    return;
  }

  case NODE_RETURN: {
    Node *value = node->c.cond;
    Type *type;

    node->type = checker->return_type;

    if (value) {
      type = check_expr(checker, value);
      if (checker->failed)
        return;
      type = decay_array_type(checker, type);
      if (!type) {
        fail_node(checker, node, "out of memory");
        return;
      }
      if (checker->return_type && type_isvoid(checker->return_type)) {
        fail_token(checker, node_token(value),
                   "return with a value in a function returning 'void'");
        return;
      }
      if (!type ||
          !((checker->return_type &&
             (checker->return_type->kind & (TYPE_STRUCT | TYPE_UNION)) &&
             checker->return_type->kind == type->kind &&
             type_iseq(checker->return_type, type)) ||
            type_assignable(checker->return_type, type, value))) {
        fail_token(
            checker, node_token(value),
            "incompatible return type '%s' for a function returning '%s'",
            type_name(type), type_name(checker->return_type));
        return;
      }
      if (checker->return_type && !is_aggregate_sem(checker->return_type))
        annotate_value(value, checker->return_type);
      return;
    }

    if (!checker->return_type || !type_isvoid(checker->return_type)) {
      fail_node(checker, node,
                "missing return value in a function returning '%s'",
                type_name(checker->return_type));
    }
    return;
  }

  case NODE_IF:
  case NODE_WHILE:
  case NODE_DO:
  case NODE_SWITCH: {
    Type *type;
    SwitchContext *saved_switch = NULL;
    SwitchContext ctx;
    int is_loop = (node->kind == NODE_WHILE || node->kind == NODE_DO);

    type = check_expr(checker, node->c.cond);

    if (checker->failed)
      return;
    if (!type ||
        (!TYPE_IS_INTEGER(type) && !TYPE_IS_FLOATING(type) &&
         !(type->kind & TYPE_POINTER)) ||
        (node->kind == NODE_SWITCH && !TYPE_IS_INTEGER(type))) {
      fail_token(
          checker, node_token(node->c.cond),
          "unsupported condition type: this slice checks int expressions "
          "only (unsupported is not invalid C)");
      return;
    }

    node->type = type;
    if (node->kind == NODE_SWITCH) {
      node->op_type = promote_integer(type);
      annotate_value(node->c.cond, node->op_type);
    } else {
      annotate_truth(node->c.cond);
    }
    /* a switch body sees its own case bookkeeping; the body of an
       iteration statement satisfies `break` and `continue` (6.8.6) */
    if (node->kind == NODE_SWITCH) {
      ctx.values = NULL;
      ctx.has_default = 0;
      saved_switch = checker->switch_ctx;
      checker->switch_ctx = &ctx;
    }
    if (is_loop)
      checker->loop_depth++;
    check_statement(checker, node->c.ifnode);
    if (node->kind == NODE_IF)
      check_statement(checker, node->c.elnode);
    if (is_loop)
      checker->loop_depth--;
    if (node->kind == NODE_SWITCH) {
      checker->switch_ctx = saved_switch;
      while (ctx.values) {
        CaseValue *next_case = ctx.values->next;
        free(ctx.values);
        ctx.values = next_case;
      }
    }
    return;
  }

  case NODE_FOR: {
    Node *init = node->loop.init;

    symtab_enter(checker->table);
    if (init) {
      if (init->kind == NODE_OBJECT || init->kind == NODE_PROTOTYPE ||
          init->kind == NODE_FUNCTION)
        check_items(checker, init);
      else
        check_expr(checker, init);
    }
    if (!checker->failed && node->loop.cond) {
      Type *type = check_expr(checker, node->loop.cond);
      if (!checker->failed) {
        node->type = type;
        annotate_truth(node->loop.cond);
      }
    }
    if (!checker->failed && node->loop.step)
      check_expr(checker, node->loop.step);
    if (!checker->failed) {
      checker->loop_depth++;
      check_statement(checker, node->loop.body);
      checker->loop_depth--;
    }
    symtab_leave(checker->table);
    return;
  }

  case NODE_CASE: {
    CaseValue *case_value;
    long long value = 0;

    if (!checker->switch_ctx) {
      fail_node(checker, node, "case label not within a switch statement");
      return;
    }
    check_expr(checker, node->c.cond);
    if (checker->failed)
      return;
    /* 6.8.1p4: the value is an integer constant expression */
    if (!eval_const_expr(checker, node->c.cond, &value))
      return;
    for (case_value = checker->switch_ctx->values; case_value;
         case_value = case_value->next) {
      if (case_value->value == value) {
        fail_node(checker, node, "duplicate case value '%lld'", value);
        if (case_value->node) {
          const Node *previous = case_value->node;
          qcc_error_note_source(
              previous->origin ? previous->origin : checker->source,
              previous->line, previous->column,
              "previous case value '%lld' was here", case_value->value);
        }
        return;
      }
    }
    case_value = (CaseValue *)calloc(1, sizeof(*case_value));
    if (!case_value) {
      fail_node(checker, node, "out of memory");
      return;
    }
    case_value->value = value;
    case_value->node = node;
    case_value->next = checker->switch_ctx->values;
    checker->switch_ctx->values = case_value;
    check_statement(checker, node->c.ifnode);
    return;
  }

  case NODE_DEFAULT:
    if (!checker->switch_ctx) {
      fail_node(checker, node, "default label not within a switch statement");
      return;
    }
    if (checker->switch_ctx->has_default) {
      fail_node(checker, node, "multiple default labels in one switch");
      if (checker->switch_ctx->default_node) {
        const Node *previous = checker->switch_ctx->default_node;
        qcc_error_note_source(previous->origin ? previous->origin
                                               : checker->source,
                              previous->line, previous->column,
                              "previous default label was here");
      }
      return;
    }
    checker->switch_ctx->has_default = 1;
    checker->switch_ctx->default_node = node;
    check_statement(checker, node->c.ifnode);
    return;

  case NODE_LABEL: {
    LabelRef *ref;

    /* remember the label with its body; the unit-end pass rejects a
       duplicate name and resolves every goto of the same body */
    if (checker->function) {
      ref = (LabelRef *)calloc(1, sizeof(*ref));
      if (!ref) {
        fail_node(checker, node, "out of memory");
        return;
      }
      ref->name = node->label;
      ref->node = node;
      ref->next = checker->function->labels;
      checker->function->labels = ref;
    }
    check_statement(checker, node->c.ifnode);
    return;
  }

  case NODE_GOTO: {
    LabelRef *ref;

    if (checker->function) {
      ref = (LabelRef *)calloc(1, sizeof(*ref));
      if (!ref) {
        fail_node(checker, node, "out of memory");
        return;
      }
      ref->name = node->label;
      ref->node = node;
      ref->next = checker->function->gotos;
      checker->function->gotos = ref;
    }
    return;
  }

  case NODE_BREAK:
    /* 6.8.6.3: `break` also exits a switch, not only a loop */
    if (!checker->loop_depth && !checker->switch_ctx) {
      fail_node(checker, node, "break statement not within loop or switch");
      return;
    }
    return;

  case NODE_CONTINUE:
    if (!checker->loop_depth) {
      fail_node(checker, node, "continue statement not within loop");
      return;
    }
    return;

  default:
    fail_node(checker, node,
              "unsupported statement: this slice checks int declarations and "
              "expressions only (unsupported is not invalid C)");
    return;
  }
}

/*
 * The first diagnostic stops the walk, but the parser built types for the
 * items the checker will never visit now.  Sweep those items and adopt
 * their types, with the types of their nested bodies, so a rejected
 * declaration earlier in the list cannot strand them (H1).
 */
static void adopt_expr_sizeof_types(Checker *checker, Node *node);
static void adopt_item_types(Checker *checker, Node *node);

static void adopt_chain_types(Checker *checker, Node *node) {
  for (; node; node = node->next)
    adopt_item_types(checker, node);
}

/* A swept expression can reach a `sizeof` whose operand the checker
 * already adopted before a later sibling failed; adopting the same
 * Type twice would double-free it at unit teardown.  Derived types
 * are never canonicalized (type_ptrto allocates fresh), so pointer
 * identity is an exact already-adopted marker.
 */
static int unit_owns_type(const Unit *unit, const Type *type) {
  size_t i;

  for (i = 0; i < unit->owned_count; i++)
    if (unit->owned_types[i] == type)
      return 1;
  return 0;
}

/* An initializer the checker never visits can still hold parser-built
 * `sizeof` type-name operands.  Traverse expression nodes only: the
 * expression members share union slots with leaves (a NODE_CONST holds
 * its Type* where an expression holds its left operand), so walking
 * anything but expressions would read a Type* back as a Node*.
 */
static void adopt_expr_sizeof_types(Checker *checker, Node *node) {
  Node *arg;

  if (!node)
    return;
  if ((node->kind == NODE_SIZEOF || node->kind == NODE_CALL) &&
      node->operand_type) {
    if (!unit_owns_type(checker->unit, node->operand_type))
      adopt_decl_type(checker->unit, node->operand_type);
    if (node->kind == NODE_SIZEOF)
      return;
  }
  if (node->kind == NODE_TERNARY) {
    adopt_expr_sizeof_types(checker, node->c.cond);
    adopt_expr_sizeof_types(checker, node->c.ifnode);
    adopt_expr_sizeof_types(checker, node->c.elnode);
    return;
  }
  if (node->kind == NODE_INITIALIZER) {
    Node *elt;
    for (elt = node->init.elements; elt; elt = elt->next) {
      Node *des;
      for (des = elt->init.designators; des; des = des->next) {
        if (des->kind == NODE_SUBSCRIPT)
          adopt_expr_sizeof_types(checker, des->e.lhs);
      }
      adopt_expr_sizeof_types(checker, elt->init.value);
    }
    return;
  }
  switch (node->kind) {
  case NODE_BINARY:
  case NODE_UNARY:
  case NODE_POSTFIX:
  case NODE_ASSIGN:
  case NODE_SIZEOF:
  case NODE_TYPECAST:
  case NODE_SUBSCRIPT:
    adopt_expr_sizeof_types(checker, node->e.lhs);
    adopt_expr_sizeof_types(checker, node->e.rhs);
    break;
  case NODE_CALL:
    adopt_expr_sizeof_types(checker, node->f.name);
    for (arg = node->f.args; arg; arg = arg->next)
      adopt_expr_sizeof_types(checker, arg);
    break;
  case NODE_ACCESS:
    /* node->access.member is a Token*, not a Node*: never walk it. */
    adopt_expr_sizeof_types(checker, node->access.object);
    break;
  default:
    break;
  }
}

static void adopt_item_types(Checker *checker, Node *node) {
  if (!node)
    return;
  if (node->kind == NODE_OBJECT || node->kind == NODE_PROTOTYPE ||
      node->kind == NODE_FUNCTION) {
    if (adopt_decl_type(checker->unit, node->type) == 0 &&
        node->kind == NODE_FUNCTION && node->decl.body &&
        node->decl.body->kind == NODE_BLOCK)
      adopt_chain_types(checker, node->decl.body->c.ifnode);
    if (node->kind == NODE_OBJECT)
      adopt_expr_sizeof_types(checker, node->decl.init);
  } else if (node->kind == NODE_BLOCK && node->c.ifnode) {
    adopt_chain_types(checker, node->c.ifnode);
  }
}

static void check_items(Checker *checker, Node *items) {
  Node *node;

  for (node = items; node; node = node->next) {
    if (checker->failed) {
      adopt_item_types(checker, node);
      continue;
    }

    switch (node->kind) {
    case NODE_OBJECT:
    case NODE_PROTOTYPE:
    case NODE_FUNCTION:
      check_decl(checker, node, 0);
      break;
    default:
      check_statement(checker, node);
      break;
    }

    /* A rejection inside this item's initializer leaves the rest of
     * that initializer unchecked, yet its parser-built expressions
     * can still hold unadopted `sizeof` operands.  The loop-top sweep
     * only covers later items, so sweep the just-failed item's
     * initializer here; check_decl already adopted the declaration's
     * own type, and adopt_expr_sizeof_types skips operands the unit
     * already owns.
     */
    if (checker->failed && node->kind == NODE_OBJECT)
      adopt_expr_sizeof_types(checker, node->decl.init);
  }
}

/* --- entry point ------------------------------------------------------- */

/*
 * Resolve the labels of every walked function body (6.8.1p3): names are
 * function-scoped, a duplicate name in one body is an error, and every
 * goto must name a label of its own body.
 */
static void resolve_labels(Checker *checker) {
  FunctionLabels *fn;
  LabelRef *label;
  LabelRef *other;

  for (fn = checker->functions; fn; fn = fn->next) {
    for (label = fn->labels; label; label = label->next) {
      for (other = label->next; other; other = other->next) {
        if (strcmp(token_text(label->name), token_text(other->name)) == 0) {
          /* the list is newest-first, so `label` re-declares `other` */
          fail_node(checker, label->node, "duplicate label '%s'",
                    token_text(label->name));
          if (other->node) {
            const Node *previous = other->node;
            qcc_error_note_source(previous->origin ? previous->origin
                                                   : checker->source,
                                  previous->line, previous->column,
                                  "previous definition of label '%s' was here",
                                  token_text(other->name));
          }
          return;
        }
      }
    }
    for (label = fn->gotos; label; label = label->next) {
      LabelRef *target;

      for (target = fn->labels; target; target = target->next) {
        if (strcmp(token_text(label->name), token_text(target->name)) == 0)
          break;
      }
      if (!target) {
        fail_node(checker, label->node, "label '%s' used but not defined",
                  token_text(label->name));
        return;
      }
    }
  }
}

static void free_label_refs(LabelRef *head) {
  while (head) {
    LabelRef *next = head->next;
    free(head);
    head = next;
  }
}

static void free_function_labels(Checker *checker) {
  FunctionLabels *fn = checker->functions;

  while (fn) {
    FunctionLabels *next = fn->next;
    free_label_refs(fn->labels);
    free_label_refs(fn->gotos);
    free(fn);
    fn = next;
  }
  checker->functions = NULL;
}

static int require_conversion(Checker *checker, Node *node,
                              unsigned char kind) {
  if (!node || node->conv_kind != kind || !node->conv_type) {
    fail_node(checker, node,
              "internal error: missing or inconsistent conversion annotation");
    return 0;
  }
  return 1;
}

static int validate_expr_tree(Checker *checker, Node *node);
static int validate_initializer_tree(Checker *checker, Node *node);

static int validate_initializer_tree(Checker *checker, Node *node) {
  Node *elt;
  if (!node || checker->failed)
    return 1;
  if (node->kind != NODE_INITIALIZER)
    return validate_expr_tree(checker, node);
  for (elt = node->init.elements; elt; elt = elt->next) {
    Node *des;
    for (des = elt->init.designators; des; des = des->next) {
      if (des->kind == NODE_SUBSCRIPT && des->e.lhs)
        if (!validate_expr_tree(checker, des->e.lhs))
          return 0;
    }
    if (!elt->init.value)
      continue;
    if (elt->init.value->kind == NODE_INITIALIZER &&
        elt->init.value->type == NULL) {
      if (!validate_initializer_tree(checker, elt->init.value))
        return 0;
    } else if (!validate_expr_tree(checker, elt->init.value)) {
      return 0;
    }
  }
  return 1;
}

static int validate_expr_tree(Checker *checker, Node *node) {
  Node *arg;
  if (!node || checker->failed)
    return 1;
  if (node->conv_kind != SEM_CONV_NONE && node->conv_kind != SEM_CONV_VALUE &&
      node->conv_kind != SEM_CONV_TRUTH) {
    fail_node(checker, node,
              "internal error: invalid conversion annotation in checked tree");
    return 0;
  }
  if (node->conv_kind != SEM_CONV_NONE && !node->conv_type) {
    fail_node(checker, node,
              "internal error: conversion annotation has no target type");
    return 0;
  }
  switch (node->kind) {
  case NODE_BINARY: {
    const char *op = node->sem_op;
    if (op && (!strcmp(op, "logand") || !strcmp(op, "logor"))) {
      if (!require_conversion(checker, node->e.lhs, SEM_CONV_TRUTH) ||
          !require_conversion(checker, node->e.rhs, SEM_CONV_TRUTH))
        return 0;
    } else if (op && !strcmp(op, "comma")) {
      if (!is_aggregate_sem(node->e.rhs ? node->e.rhs->type : NULL) &&
          !require_conversion(checker, node->e.rhs, SEM_CONV_VALUE))
        return 0;
    } else {
      if (!node->op_type || !node->op_type->kind) {
        fail_node(checker, node,
                  "internal error: missing binary operation type");
        return 0;
      }
      if (!require_conversion(checker, node->e.lhs, SEM_CONV_VALUE) ||
          !require_conversion(checker, node->e.rhs, SEM_CONV_VALUE))
        return 0;
    }
    return validate_expr_tree(checker, node->e.lhs) &&
           validate_expr_tree(checker, node->e.rhs);
  }
  case NODE_UNARY: {
    const char *op = node->sem_op;
    if (op && !strcmp(op, "lognot")) {
      if (!require_conversion(checker, node->e.lhs, SEM_CONV_TRUTH))
        return 0;
    } else if (op && (!strcmp(op, "deref") || !strcmp(op, "pos") ||
                      !strcmp(op, "neg") || !strcmp(op, "bitnot"))) {
      if (!require_conversion(checker, node->e.lhs, SEM_CONV_VALUE))
        return 0;
    } else if (op && (!strcmp(op, "inc") || !strcmp(op, "dec"))) {
      if (!node->op_type || !node->op_type->kind) {
        fail_node(checker, node,
                  "internal error: missing increment operation type");
        return 0;
      }
    }
    return validate_expr_tree(checker, node->e.lhs);
  }
  case NODE_POSTFIX:
    if (!node->op_type || !node->op_type->kind) {
      fail_node(checker, node,
                "internal error: missing postfix operation type");
      return 0;
    }
    return validate_expr_tree(checker, node->e.lhs);
  case NODE_ASSIGN: {
    if (!node->op_type || !node->op_type->kind) {
      fail_node(checker, node,
                "internal error: missing assignment operation type");
      return 0;
    }
    if (!is_aggregate_sem(node->e.rhs ? node->e.rhs->type : NULL) &&
        !require_conversion(checker, node->e.rhs, SEM_CONV_VALUE))
      return 0;
    return validate_expr_tree(checker, node->e.lhs) &&
           validate_expr_tree(checker, node->e.rhs);
  }
  case NODE_TERNARY:
    if (!require_conversion(checker, node->c.cond, SEM_CONV_TRUTH))
      return 0;
    if (!is_aggregate_sem(node->type) &&
        !(node->type && (node->type->kind & TYPE_VOID))) {
      if (!require_conversion(checker, node->c.ifnode, SEM_CONV_VALUE) ||
          !require_conversion(checker, node->c.elnode, SEM_CONV_VALUE))
        return 0;
    }
    return validate_expr_tree(checker, node->c.cond) &&
           validate_expr_tree(checker, node->c.ifnode) &&
           validate_expr_tree(checker, node->c.elnode);
  case NODE_CALL:
    if (node->sem_op && (!strcmp(node->sem_op, "qcc_atomic") ||
                         !strcmp(node->sem_op, "va_arg")))
      break;
    if (node->sem_op && !strcmp(node->sem_op, "call")) {
      for (arg = node->f.args; arg; arg = arg->next) {
        if (!is_aggregate_sem(arg->type) &&
            !require_conversion(checker, arg, SEM_CONV_VALUE))
          return 0;
      }
    }
    if (node->sem_op && !strcmp(node->sem_op, "builtin_expect")) {
      for (arg = node->f.args; arg; arg = arg->next)
        if (!require_conversion(checker, arg, SEM_CONV_VALUE))
          return 0;
    }
    if (!validate_expr_tree(checker, node->f.name))
      return 0;
    for (arg = node->f.args; arg; arg = arg->next)
      if (!validate_expr_tree(checker, arg))
        return 0;
    break;
  case NODE_SUBSCRIPT:
    if (!require_conversion(checker, node->e.rhs, SEM_CONV_VALUE))
      return 0;
    return validate_expr_tree(checker, node->e.lhs) &&
           validate_expr_tree(checker, node->e.rhs);
  case NODE_TYPECAST:
    if (!require_conversion(checker, node->e.lhs, SEM_CONV_VALUE))
      return 0;
    return validate_expr_tree(checker, node->e.lhs);
  case NODE_INITIALIZER:
    return validate_initializer_tree(checker, node);
  case NODE_ACCESS:
    return validate_expr_tree(checker, node->access.object);
  case NODE_SIZEOF:
    if (node->e.lhs)
      return validate_expr_tree(checker, node->e.lhs);
    break;
  case NODE_IDENT:
  case NODE_CONST:
  case NODE_STRING:
    break;
  default:
    break;
  }
  return 1;
}

static int validate_object_node(Checker *checker, Node *n) {
  if (!n || n->kind != NODE_OBJECT || !n->decl.init)
    return 1;
  if (n->decl.init->kind == NODE_INITIALIZER && n->decl.init->type == NULL)
    return validate_initializer_tree(checker, n->decl.init);
  if (n->type && !is_aggregate_sem(n->type) &&
      !require_conversion(checker, n->decl.init, SEM_CONV_VALUE))
    return 0;
  return validate_expr_tree(checker, n->decl.init);
}

static int validate_decl_tree(Checker *checker, Node *node);

static int validate_stmt_tree(Checker *checker, Node *node) {
  Node *n;
  for (n = node; n && !checker->failed; n = n->next) {
    switch (n->kind) {
    case NODE_NULL:
    case NODE_PROTOTYPE:
      break;
    case NODE_ASM: {
      AsmStmt *stmt = n->asmstmt;
      if (stmt) {
        for (size_t k = 0; k < stmt->noutputs; k++)
          if (!validate_expr_tree(checker, stmt->outputs[k].expr))
            return 0;
        for (size_t k = 0; k < stmt->ninputs; k++)
          if (!validate_expr_tree(checker, stmt->inputs[k].expr))
            return 0;
      }
      break;
    }
    case NODE_BLOCK:
      if (!validate_stmt_tree(checker, n->c.ifnode))
        return 0;
      break;
    case NODE_EXPR:
      if (!validate_expr_tree(checker, n->c.cond))
        return 0;
      break;
    case NODE_RETURN:
      if (n->c.cond) {
        if (n->type && !is_aggregate_sem(n->type) &&
            !require_conversion(checker, n->c.cond, SEM_CONV_VALUE))
          return 0;
        if (!validate_expr_tree(checker, n->c.cond))
          return 0;
      }
      break;
    case NODE_IF:
      if (!require_conversion(checker, n->c.cond, SEM_CONV_TRUTH) ||
          !validate_expr_tree(checker, n->c.cond) ||
          !validate_stmt_tree(checker, n->c.ifnode) ||
          !validate_stmt_tree(checker, n->c.elnode))
        return 0;
      break;
    case NODE_WHILE:
    case NODE_DO:
      if (!require_conversion(checker, n->c.cond, SEM_CONV_TRUTH) ||
          !validate_expr_tree(checker, n->c.cond) ||
          !validate_stmt_tree(checker, n->c.ifnode))
        return 0;
      break;
    case NODE_SWITCH:
      if (!n->op_type || !n->op_type->kind ||
          !require_conversion(checker, n->c.cond, SEM_CONV_VALUE) ||
          !validate_expr_tree(checker, n->c.cond) ||
          !validate_stmt_tree(checker, n->c.ifnode))
        return 0;
      break;
    case NODE_FOR:
      if (n->loop.init) {
        Node *init = n->loop.init;
        if (init->kind == NODE_OBJECT || init->kind == NODE_PROTOTYPE ||
            init->kind == NODE_FUNCTION) {
          Node *d;
          for (d = init; d && !checker->failed; d = d->next) {
            if (d->kind != NODE_OBJECT)
              break;
            if (!validate_object_node(checker, d))
              return 0;
          }
        } else if (!validate_expr_tree(checker, init)) {
          return 0;
        }
      }
      if (n->loop.cond &&
          (!require_conversion(checker, n->loop.cond, SEM_CONV_TRUTH) ||
           !validate_expr_tree(checker, n->loop.cond)))
        return 0;
      if (n->loop.step && !validate_expr_tree(checker, n->loop.step))
        return 0;
      if (!validate_stmt_tree(checker, n->loop.body))
        return 0;
      break;
    case NODE_CASE:
      if (n->c.cond && !validate_expr_tree(checker, n->c.cond))
        return 0;
      if (!validate_stmt_tree(checker, n->c.ifnode))
        return 0;
      break;
    case NODE_DEFAULT:
    case NODE_LABEL:
      if (!validate_stmt_tree(checker, n->c.ifnode))
        return 0;
      break;
    case NODE_BREAK:
    case NODE_CONTINUE:
    case NODE_GOTO:
      break;
    case NODE_OBJECT:
      if (!validate_object_node(checker, n))
        return 0;
      break;
    case NODE_TRANSLATION_UNIT:
      if (!validate_decl_tree(checker, n->decl.body))
        return 0;
      break;
    default:
      break;
    }
  }
  return 1;
}

static int validate_decl_tree(Checker *checker, Node *node) {
  Node *n;
  for (n = node; n && !checker->failed; n = n->next) {
    if (n->kind == NODE_FUNCTION) {
      if (n->decl.body && !validate_stmt_tree(checker, n->decl.body))
        return 0;
    } else if (n->kind == NODE_OBJECT) {
      if (!validate_object_node(checker, n))
        return 0;
    } else if (n->kind == NODE_TRANSLATION_UNIT) {
      if (!validate_decl_tree(checker, n->decl.body))
        return 0;
    } else if (!validate_stmt_tree(checker, n)) {
      return 0;
    }
  }
  return 1;
}

int semantics_check(Unit *unit) {
  Checker checker;
  Node *items;

  if (!unit || !unit->tree || !unit->table)
    return 1;

  checker.unit = unit;
  checker.source = (unit->lexer && unit->lexer->pp_source)
                       ? unit->lexer->pp_source
                       : unit->source;
  checker.table = unit->table;
  checker.target = unit->target ? unit->target : target_x86_64_linux();
  checker.return_type = NULL;
  checker.next_id = 1;
  checker.failed = 0;
  checker.loop_depth = 0;
  checker.switch_ctx = NULL;
  checker.function = NULL;
  checker.functions = NULL;

  /* a previous run of the same unit must not leak its bindings */
  Token **enum_idents = NULL;
  long long *enum_values = NULL;
  size_t enum_count = 0;
  for (size_t i = 0; i < checker.table->symbol_count; i++) {
    Symbol *sym = checker.table->symbols[i];
    if (sym && sym->is_enum_const)
      enum_count++;
  }
  if (enum_count) {
    size_t j = 0;
    enum_idents = calloc(enum_count, sizeof(*enum_idents));
    enum_values = calloc(enum_count, sizeof(*enum_values));
    if (!enum_idents || !enum_values) {
      free(enum_idents);
      free(enum_values);
      return 1;
    }
    for (size_t i = 0; i < checker.table->symbol_count; i++) {
      Symbol *sym = checker.table->symbols[i];
      if (sym && sym->is_enum_const) {
        enum_idents[j] = sym->ident;
        enum_values[j] = sym->enum_value;
        j++;
      }
    }
  }
  symtab_reset(checker.table);
  for (size_t i = 0; i < enum_count; i++) {
    Symbol *en = symbol_create(STORE_AUTO, pred_int, enum_idents[i]);
    if (!en) {
      free(enum_idents);
      free(enum_values);
      return 1;
    }
    en->is_enum_const = true;
    en->enum_value = enum_values[i];
    if (symtab_install(checker.table, en) < 0) {
      free(enum_idents);
      free(enum_values);
      return 1;
    }
  }
  free(enum_idents);
  free(enum_values);

  items = (unit->tree->kind == NODE_TRANSLATION_UNIT) ? unit->tree->decl.body
                                                      : unit->tree;

  check_items(&checker, items);
  if (!checker.failed && !validate_decl_tree(&checker, items))
    return 1;

  /* labels resolve at the end of the unit: every body is known by then */
  if (!checker.failed)
    resolve_labels(&checker);
  free_function_labels(&checker);

  return checker.failed ? 1 : 0;
}
