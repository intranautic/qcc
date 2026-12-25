#include <stdio.h>
#include <stdlib.h>

#include "qcc/ast.h"

const char *ast_kindname(int kind) {
  switch (kind) {
  case NODE_PROGRAM:
    return "NODE_PROGRAM";
  case NODE_TYPE:
    return "NODE_TYPE";
  case NODE_BINARY:
    return "NODE_BINARY";
  case NODE_UNARY:
    return "NODE_UNARY";
  case NODE_POSTFIX:
    return "NODE_POSTFIX";
  case NODE_ASSIGN:
    return "NODE_ASSIGN";
  case NODE_ACCESS:
    return "NODE_ACCESS";
  case NODE_CALL:
    return "NODE_CALL";
  case NODE_SUBSCRIPT:
    return "NODE_SUBSCRIPT";
  case NODE_TYPECAST:
    return "NODE_TYPECAST";
  case NODE_SIZEOF:
    return "NODE_SIZEOF";
  case NODE_TERNARY:
    return "NODE_TERNARY";
  case NODE_CONST:
    return "NODE_CONST";
  case NODE_STRING:
    return "NODE_STRING";
  case NODE_IDENT:
    return "NODE_IDENT";
  case NODE_LABEL:
    return "NODE_LABEL";
  case NODE_BLOCK:
    return "NODE_BLOCK";
  case NODE_NULL:
    return "NODE_NULL";
  case NODE_EXPR:
    return "NODE_EXPR";
  case NODE_IF:
    return "NODE_IF";
  case NODE_ELSE:
    return "NODE_ELSE";
  case NODE_WHILE:
    return "NODE_WHILE";
  case NODE_FOR:
    return "NODE_FOR";
  case NODE_DO:
    return "NODE_DO";
  case NODE_SWITCH:
    return "NODE_SWITCH";
  case NODE_CASE:
    return "NODE_CASE";
  case NODE_DEFAULT:
    return "NODE_DEFAULT";
  case NODE_GOTO:
    return "NODE_GOTO";
  case NODE_CONTINUE:
    return "NODE_CONTINUE";
  case NODE_BREAK:
    return "NODE_BREAK";
  case NODE_RETURN:
    return "NODE_RETURN";
  case NODE_ASM:
    return "NODE_ASM";
  case NODE_DECL:
    return "NODE_DECL";
  case NODE_ENUM:
    return "NODE_ENUM";
  case NODE_STRUCT:
    return "NODE_STRUCT";
  case NODE_UNION:
    return "NODE_UNION";
  case NODE_ARRAY:
    return "NODE_ARRAY";
  case NODE_VARIABLE:
    return "NODE_VARIABLE";
  case NODE_FUNCTION:
    return "NODE_FUNCTION";
  case NODE_INITIALIZER:
    return "NODE_INITIALIZER";
  case NODE_TRANSLATION_UNIT:
    return "NODE_TRANSLATION_UNIT";
  case NODE_OBJECT:
    return "NODE_OBJECT";
  case NODE_PROTOTYPE:
    return "NODE_PROTOTYPE";
  default:
    return "NODE_UNKNOWN";
  }
}

static void dump_list(const Node *head, int depth);

static void dump_indent(int depth) {
  int i;
  for (i = 0; i < depth; i++)
    fputs("  ", stdout);
  return;
}

/* one space, then the spelling of the token the node is named after */
static void dump_spelling(const Token *token) {
  if (token && token->spelling)
    printf(" %s", token->spelling);
  return;
}

static void dump_children(const Node *node, int depth) {
  switch (node->kind) {
  case NODE_TRANSLATION_UNIT:
    dump_list(node->decl.body, depth);
    break;
  case NODE_OBJECT:
    dump_list(node->decl.init, depth);
    break;
  case NODE_PROTOTYPE:
    dump_list(node->decl.params, depth);
    break;
  case NODE_FUNCTION:
    dump_list(node->decl.params, depth);
    dump_list(node->decl.body, depth);
    break;
  case NODE_BLOCK:
    dump_list(node->c.ifnode, depth);
    break;
  case NODE_IF:
  case NODE_TERNARY:
    dump_list(node->c.cond, depth);
    dump_list(node->c.ifnode, depth);
    dump_list(node->c.elnode, depth);
    break;
  case NODE_WHILE:
  case NODE_SWITCH:
  case NODE_CASE:
  case NODE_DEFAULT:
  case NODE_EXPR:
  case NODE_RETURN:
    dump_list(node->c.cond, depth);
    dump_list(node->c.ifnode, depth);
    break;
  // `do` runs its body before re-testing the condition; the body leads
  // the dump so the printed order matches the execution order.
  case NODE_DO:
    dump_list(node->c.ifnode, depth);
    dump_list(node->c.cond, depth);
    break;
  // `label` and `c.cond` share the first union slot: only the statement of
  // a labelled statement lives in a child field.
  case NODE_LABEL:
    dump_list(node->c.ifnode, depth);
    break;
  case NODE_FOR:
    dump_list(node->loop.init, depth);
    dump_list(node->loop.cond, depth);
    dump_list(node->loop.step, depth);
    dump_list(node->loop.body, depth);
    break;
  case NODE_BINARY:
  case NODE_UNARY:
  case NODE_POSTFIX:
  case NODE_ASSIGN:
  case NODE_SUBSCRIPT:
  case NODE_TYPECAST:
  case NODE_SIZEOF:
    dump_list(node->e.lhs, depth);
    dump_list(node->e.rhs, depth);
    break;
  case NODE_CALL:
    dump_list(node->f.name, depth);
    dump_list(node->f.args, depth);
    break;
  case NODE_ACCESS:
    dump_list(node->access.object, depth);
    break;
  default:
    break;
  }
  return;
}

static const char *linkage_name(int linkage) {
  switch (linkage) {
  case SYMBOL_LINKAGE_INTERNAL:
    return "internal";
  case SYMBOL_LINKAGE_EXTERNAL:
    return "external";
  default:
    return "none";
  }
}

static const char *duration_name(int duration) {
  return (duration == SYMBOL_DURATION_STATIC) ? "static" : "automatic";
}

/*
 * Semantic annotations appended after the kind name and spelling.  They only
 * ever extend a dump line: the spelling the Task 3 dump printed is untouched.
 */
static void dump_semantics(const Node *node) {
  const Symbol *symbol = node->symbol;
  const Type *type = node->type;

  switch (node->kind) {
  case NODE_OBJECT:
    if (node->binding_id > 0)
      printf(" #%d", node->binding_id);
    if (symbol && type) {
      printf(" %s size=%d align=%d linkage=%s duration=%s", type_name(type),
             type->size, type->align, linkage_name(symbol->linkage),
             duration_name(symbol->duration));
    }
    if (node->sem_flags & SEM_PARAMETER) {
      printf(" parameter");
      dump_spelling(node->decl.name);
      printf(" #%d", node->binding_id);
    }
    break;
  case NODE_PROTOTYPE:
  case NODE_FUNCTION:
    if (node->binding_id > 0)
      printf(" #%d", node->binding_id);
    if (symbol && type && type_isfunc((Type *)type)) {
      printf(" function %s params=%d linkage=%s duration=%s",
             type_name(type->ty_func.rtype), type->param_count,
             linkage_name(symbol->linkage), duration_name(symbol->duration));
    }
    break;
  case NODE_IDENT:
    if (symbol && type) {
      const char *name = symbol_name(node->ident.name);
      if (node->sem_flags & SEM_DESIGNATOR)
        printf(" %s %s #%d", type_name(type), name ? name : "",
               node->binding_id);
      else if (node->sem_flags & SEM_LVALUE)
        printf(" lvalue %s %s #%d", type_name(type), name ? name : "",
               node->binding_id);
      else
        printf(" load %s %s #%d", type_name(type), name ? name : "",
               node->binding_id);
    }
    break;
  case NODE_CONST:
    if (type) {
      printf(" constant %s", type_name(type));
      dump_spelling(node->v.value);
    }
    break;
  case NODE_BINARY:
  case NODE_UNARY:
  case NODE_POSTFIX:
  case NODE_ASSIGN:
    dump_spelling(node->e.op);
    if (node->sem_op)
      printf(" %s", node->sem_op);
    if (type)
      printf(" %s", type_name(type));
    break;
  case NODE_SIZEOF:
    /* folds to the operand's target size; the type-name form also
       names the operand's type, the expression form shows the checked
       operand node as a child instead */
    if (type) {
      const Type *operand =
          node->e.lhs ? node->e.lhs->type : node->operand_type;
      printf(" constant %s %d", type_name(type), operand ? operand->size : 0);
      if (!node->e.lhs && operand)
        printf(" of %s", type_name(operand));
    }
    break;
  case NODE_RETURN:
    if (type)
      printf(" return %s", type_name(type));
    break;
  case NODE_IF:
  case NODE_WHILE:
  case NODE_DO:
  case NODE_FOR:
  case NODE_SWITCH:
    if (type)
      printf(" condition %s", type_name(type));
    break;
  default:
    break;
  }
  return;
}

static void dump_node(const Node *node, int depth) {
  if (!node)
    return;

  dump_indent(depth);
  fputs(ast_kindname(node->kind), stdout);
  switch (node->kind) {
  case NODE_TRANSLATION_UNIT:
  case NODE_OBJECT:
  case NODE_PROTOTYPE:
  case NODE_FUNCTION:
    dump_spelling(node->decl.name);
    break;
  case NODE_IDENT:
    dump_spelling(node->ident.name);
    break;
  case NODE_CONST:
  case NODE_STRING:
    dump_spelling(node->v.value);
    break;
  case NODE_LABEL:
  case NODE_GOTO:
    dump_spelling(node->label);
    break;
  case NODE_ACCESS:
    dump_spelling(node->access.member);
    break;
  default:
    break;
  }
  dump_semantics(node);
  fputc('\n', stdout);
  dump_children(node, depth + 1);
  return;
}

static void dump_list(const Node *head, int depth) {
  const Node *node;
  for (node = head; node; node = node->next)
    dump_node(node, depth);
  return;
}

void ast_dump(Node *root, int depth) {
  dump_list(root, depth);
  return;
}

static void destroy_node(Node *node) {
  if (!node)
    return;

  switch (node->kind) {
  case NODE_TRANSLATION_UNIT:
    ast_destroy(node->decl.body);
    break;
  case NODE_OBJECT:
    ast_destroy(node->decl.init);
    break;
  case NODE_PROTOTYPE:
    ast_destroy(node->decl.params);
    break;
  case NODE_FUNCTION:
    ast_destroy(node->decl.params);
    ast_destroy(node->decl.body);
    break;
  case NODE_BLOCK:
    ast_destroy(node->c.ifnode);
    break;
  case NODE_IF:
  case NODE_TERNARY:
    ast_destroy(node->c.cond);
    ast_destroy(node->c.ifnode);
    ast_destroy(node->c.elnode);
    break;
  case NODE_WHILE:
  case NODE_DO:
  case NODE_SWITCH:
  case NODE_CASE:
  case NODE_DEFAULT:
  case NODE_EXPR:
  case NODE_RETURN:
    ast_destroy(node->c.cond);
    ast_destroy(node->c.ifnode);
    break;
  case NODE_LABEL:
    ast_destroy(node->c.ifnode);
    break;
  case NODE_FOR:
    ast_destroy(node->loop.init);
    ast_destroy(node->loop.cond);
    ast_destroy(node->loop.step);
    ast_destroy(node->loop.body);
    break;
  case NODE_BINARY:
  case NODE_UNARY:
  case NODE_POSTFIX:
  case NODE_ASSIGN:
  case NODE_SUBSCRIPT:
  case NODE_TYPECAST:
  case NODE_SIZEOF:
    ast_destroy(node->e.lhs);
    ast_destroy(node->e.rhs);
    break;
  case NODE_CALL:
    ast_destroy(node->f.name);
    ast_destroy(node->f.args);
    break;
  case NODE_ACCESS:
    ast_destroy(node->access.object);
    break;
  default:
    break;
  }

  free(node);
  return;
}

void ast_destroy(Node *root) {
  Node *next;
  while (root) {
    next = root->next;
    destroy_node(root);
    root = next;
  }
  return;
}

static void free_asm_stmt(AsmStmt *stmt) {
  if (!stmt)
    return;
  free(stmt->tmpl);
  for (size_t i = 0; i < stmt->noutputs; i++) {
    free(stmt->outputs[i].name);
    free(stmt->outputs[i].constraint);
  }
  free(stmt->outputs);
  for (size_t i = 0; i < stmt->ninputs; i++) {
    free(stmt->inputs[i].name);
    free(stmt->inputs[i].constraint);
  }
  free(stmt->inputs);
  for (size_t i = 0; i < stmt->nclobbers; i++)
    free(stmt->clobbers[i]);
  free(stmt->clobbers);
  free(stmt);
}

void ast_destroy_all(Node **nodes, size_t count) {
  size_t i;
  if (!nodes)
    return;

  for (i = 0; i < count; i++) {
    if (nodes[i] && nodes[i]->kind == NODE_ASM)
      free_asm_stmt(nodes[i]->asmstmt);
    free(nodes[i]);
    nodes[i] = NULL;
  }
  return;
}

void ast_fold(Node *root) {
  (void)root;
  return;
}
