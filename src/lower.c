#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/lower.h"
#include "qcc/charlit.h"

typedef struct Slot {
  int id;
  IrValue addr;
} Slot;

typedef struct LabelTarget {
  char *name;
  IrBlock *block;
} LabelTarget;

typedef struct CaseEnt {
  Node *node;
  IrBlock *block;
} CaseEnt;

typedef struct SwitchCtx {
  CaseEnt *cases;
  size_t count, cap;
} SwitchCtx;

typedef struct Lower {
  Unit *unit;
  IrModule *module;
  IrFunction *fn;
  IrBlock *entry;
  IrBlock *cur;
  Type *return_type;
  int failed;
  int next_block;
  int next_label;
  Slot *slots;
  size_t slot_count, slot_cap;
  IrBlock *breaks[128];
  int break_depth;
  IrBlock *continues[128];
  int continue_depth;
  SwitchCtx *switches[64];
  int switch_depth;
  LabelTarget *labels;
  size_t label_count, label_cap;
} Lower;

static int fail_at(Lower *l, const Node *node, const char *fmt, ...) {
  char msg[512];
  va_list ap;
  Source *src = (node && node->origin) ? node->origin : l->unit->source;
  int line = (node && node->line > 0) ? node->line : 1;
  int col = (node && node->column > 0) ? node->column : 1;

  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  l->failed = 1;
  return source_error(src, line, col, "%s", msg);
}

static IrType ir_type_of(const Type *t) {
  if (!t)
    return IR_INVALID;
  if (t->kind & TYPE_VOID)
    return IR_VOID;
  if (t->kind & TYPE_POINTER)
    return IR_PTR;
  if (t->kind == TYPE_BOOL)
    return IR_W;
  if (TYPE_IS_INTEGER(t))
    return t->size <= 4 ? IR_W : IR_L;
  return IR_INVALID;
}

static int slot_find(Lower *l, int id, IrValue *out) {
  for (size_t k = 0; k < l->slot_count; k++) {
    if (l->slots[k].id == id) {
      if (out)
        *out = l->slots[k].addr;
      return 1;
    }
  }
  return 0;
}

static int slot_add(Lower *l, int id, IrValue addr) {
  if (l->slot_count == l->slot_cap) {
    size_t cap = l->slot_cap ? l->slot_cap * 2 : 16;
    Slot *grown = (Slot *)realloc(l->slots, cap * sizeof *grown);
    if (!grown)
      return -1;
    l->slots = grown;
    l->slot_cap = cap;
  }
  l->slots[l->slot_count++] = (Slot){id, addr};
  return 0;
}

static IrBlock *new_block(Lower *l) {
  char name[32];
  snprintf(name, sizeof name, "b%d", l->next_block++);
  return ir_block(l->fn, name);
}

static IrBlock *label_block(Lower *l, const Token *tok, const Node *at) {
  const char *name = (tok && tok->spelling) ? tok->spelling : "";

  for (size_t k = 0; k < l->label_count; k++)
    if (!strcmp(l->labels[k].name, name))
      return l->labels[k].block;

  char bname[96];
  snprintf(bname, sizeof bname, "L%d", l->next_label++);
  IrBlock *b = ir_block(l->fn, bname);
  if (!b) {
    fail_at(l, at, "out of memory while lowering label");
    return NULL;
  }
  if (l->label_count == l->label_cap) {
    size_t cap = l->label_cap ? l->label_cap * 2 : 8;
    LabelTarget *grown = (LabelTarget *)realloc(l->labels, cap * sizeof *grown);
    if (!grown) {
      fail_at(l, at, "out of memory while lowering label");
      return NULL;
    }
    l->labels = grown;
    l->label_cap = cap;
  }
  l->labels[l->label_count].name = strdup(name);
  if (!l->labels[l->label_count].name) {
    fail_at(l, at, "out of memory while lowering label");
    return NULL;
  }
  l->labels[l->label_count].block = b;
  l->label_count++;
  return b;
}

static void emit_jmp(Lower *l, IrBlock *target) {
  if (l->cur && l->cur->term == IR_OPEN && l->cur != target)
    ir_jmp(l->cur, target);
}

static IrValue convert_value(Lower *l, IrValue v, const Type *target,
  const Node *where) {
  IrType want = ir_type_of(target);
  if (want == IR_INVALID) {
    fail_at(l, where, "unsupported type in IR lowering");
    return ir_none();
  }
  if (v.type == want)
    return v;
  if (!v.temp && !v.global) {
    /* An immediate can be retagged and resized directly. */
    int64_t imm = v.imm;
    if (want == IR_W)
      imm = (int32_t)imm;
    else if (want == IR_L && v.type == IR_W)
      imm = (int64_t)(int32_t)imm;
    else if (want == IR_PTR && v.type == IR_W)
      imm = (int64_t)(uint32_t)imm;
    return ir_imm(want, imm);
  }
  if (v.type == IR_W && (want == IR_L || want == IR_PTR)) {
    IrValue dest = ir_temp(l->fn, want);
    if (ir_ext(l->cur, dest, v, want == IR_PTR) != 0) {
      fail_at(l, where, "cannot lower widening conversion in IR lowering");
      return ir_none();
    }
    return dest;
  }
  if (want == IR_W && (v.type == IR_L || v.type == IR_PTR)) {
    IrValue dest = ir_temp(l->fn, IR_W);
    if (ir_trunc(l->cur, dest, v) != 0) {
      fail_at(l, where, "cannot lower narrowing conversion in IR lowering");
      return ir_none();
    }
    return dest;
  }
  if ((v.type == IR_L && want == IR_PTR) ||
      (v.type == IR_PTR && want == IR_L)) {
    IrValue dest = ir_temp(l->fn, want);
    if (ir_append(l->cur, IR_COPY, dest, v, ir_none()) != 0) {
      fail_at(l, where, "cannot lower pointer conversion in IR lowering");
      return ir_none();
    }
    return dest;
  }
  fail_at(l, where, "unsupported implicit conversion in IR lowering");
  return ir_none();
}

static IrValue to_bool(Lower *l, IrValue v, const Node *where) {
  if (l->failed)
    return ir_none();
  if (v.type != IR_W && v.type != IR_L && v.type != IR_PTR) {
    fail_at(l, where, "unsupported condition type in IR lowering");
    return ir_none();
  }
  IrValue dest = ir_temp(l->fn, IR_W);
  if (ir_append(l->cur, IR_NE, dest, v, ir_imm(v.type, 0)) != 0) {
    fail_at(l, where, "cannot lower condition");
    return ir_none();
  }
  return dest;
}

static int eval_const_int(Node *node, int64_t *out);

static int parse_int_literal(const char *s, int64_t *out) {
  char *end = NULL;
  unsigned long long u;
  if (!s || !*s)
    return -1;
  if (s[0] == '\'' || (s[0] == 'L' && s[1] == '\''))
    return char_literal_eval(s, out);
  if (s[0] == 'L')
    return -1;
  u = strtoull(s, &end, 0);
  if (end == s)
    return -1;
  *out = (int64_t)u;
  return 0;
}

static int eval_const_int(Node *node, int64_t *out) {
  int64_t a, b;

  if (!node || !out)
    return -1;
  switch (node->kind) {
  case NODE_CONST:
    return parse_int_literal(node->v.value ? node->v.value->spelling : NULL,
      out);
  case NODE_SIZEOF: {
    Type *t = node->operand_type;
    if (!t && node->e.lhs)
      t = node->e.lhs->type;
    if (!t)
      return -1;
    *out = t->size;
    return 0;
  }
  case NODE_UNARY:
    if (eval_const_int(node->e.lhs, &a) != 0)
      return -1;
    if (node->sem_op && !strcmp(node->sem_op, "pos")) { *out = a; return 0; }
    if (node->sem_op && !strcmp(node->sem_op, "neg")) { *out = -a; return 0; }
    if (node->sem_op && !strcmp(node->sem_op, "bitnot")) { *out = ~a; return 0; }
    if (node->sem_op && !strcmp(node->sem_op, "lognot")) { *out = !a; return 0; }
    return -1;
  case NODE_BINARY: {
    const char *op = node->sem_op;
    if (!op)
      return -1;
    if (!strcmp(op, "logand")) {
      if (eval_const_int(node->e.lhs, &a) != 0)
        return -1;
      if (!a) { *out = 0; return 0; }
      if (eval_const_int(node->e.rhs, &b) != 0)
        return -1;
      *out = !!b;
      return 0;
    }
    if (!strcmp(op, "logor")) {
      if (eval_const_int(node->e.lhs, &a) != 0)
        return -1;
      if (a) { *out = 1; return 0; }
      if (eval_const_int(node->e.rhs, &b) != 0)
        return -1;
      *out = !!b;
      return 0;
    }
    if (eval_const_int(node->e.lhs, &a) != 0 ||
        eval_const_int(node->e.rhs, &b) != 0)
      return -1;
    if (!strcmp(op, "comma")) { *out = b; return 0; }
    if (!strcmp(op, "add")) { *out = a + b; return 0; }
    if (!strcmp(op, "sub")) { *out = a - b; return 0; }
    if (!strcmp(op, "mul")) { *out = a * b; return 0; }
    if (!strcmp(op, "div")) { if (!b) return -1; *out = a / b; return 0; }
    if (!strcmp(op, "mod")) { if (!b) return -1; *out = a % b; return 0; }
    if (!strcmp(op, "and")) { *out = a & b; return 0; }
    if (!strcmp(op, "or")) { *out = a | b; return 0; }
    if (!strcmp(op, "xor")) { *out = a ^ b; return 0; }
    if (!strcmp(op, "shl")) { *out = (int64_t)((uint64_t)a << (b & 63)); return 0; }
    if (!strcmp(op, "shr")) { *out = a >> (b & 63); return 0; }
    if (!strcmp(op, "eq")) { *out = a == b; return 0; }
    if (!strcmp(op, "ne")) { *out = a != b; return 0; }
    if (!strcmp(op, "lt")) { *out = a < b; return 0; }
    if (!strcmp(op, "le")) { *out = a <= b; return 0; }
    if (!strcmp(op, "gt")) { *out = a > b; return 0; }
    if (!strcmp(op, "ge")) { *out = a >= b; return 0; }
    return -1;
  }
  case NODE_TERNARY:
    if (eval_const_int(node->c.cond, &a) != 0)
      return -1;
    return eval_const_int(a ? node->c.ifnode : node->c.elnode, out);
  default:
    return -1;
  }
}

static IrValue lower_expr(Lower *l, Node *node);
static void lower_stmt(Lower *l, Node *node);
static void lower_stmt_list(Lower *l, Node *node);

static int alloc_local_slot(Lower *l, Node *node, Type *type, int id) {
  IrType it = ir_type_of(type);
  int size;
  IrValue addr;

  if (it != IR_W && it != IR_L && it != IR_PTR) {
    fail_at(l, node, "unsupported local type in IR lowering");
    return -1;
  }
  size = type->size;
  if (size <= 0)
    size = it == IR_W ? 4 : 8;
  if (size <= 4)
    size = 4;
  else if (size <= 8)
    size = 8;
  else if (size <= 16)
    size = 16;
  else {
    fail_at(l, node, "unsupported local size in IR lowering");
    return -1;
  }
  addr = ir_temp(l->fn, IR_PTR);
  if (ir_alloc(l->entry, addr, size) != 0) {
    fail_at(l, node, "cannot allocate local in IR lowering");
    return -1;
  }
  if (slot_add(l, id, addr) != 0) {
    fail_at(l, node, "out of memory while lowering");
    return -1;
  }
  return 0;
}

/* Pre-scan all automatic declarations so their stack slots are allocated in
   the entry block exactly once. */
static void collect_locals(Lower *l, Node *node) {
  Node *n;
  if (!node || l->failed)
    return;
  for (n = node; n && !l->failed; n = n->next) {
    switch (n->kind) {
    case NODE_OBJECT:
      if (n->symbol && n->symbol->duration == SYMBOL_DURATION_AUTOMATIC &&
          !n->symbol->is_parameter) {
        int id = n->symbol->id ? n->symbol->id : n->binding_id;
        IrValue dummy;
        if (!slot_find(l, id, &dummy))
          alloc_local_slot(l, n, n->type, id);
      }
      break;
    case NODE_BLOCK:
      collect_locals(l, n->c.ifnode);
      break;
    case NODE_IF:
      collect_locals(l, n->c.ifnode);
      collect_locals(l, n->c.elnode);
      break;
    case NODE_WHILE:
    case NODE_DO:
      collect_locals(l, n->c.ifnode);
      break;
    case NODE_FOR:
      if (n->loop.init &&
          (n->loop.init->kind == NODE_OBJECT ||
           n->loop.init->kind == NODE_PROTOTYPE ||
           n->loop.init->kind == NODE_FUNCTION))
        collect_locals(l, n->loop.init);
      collect_locals(l, n->loop.body);
      break;
    case NODE_SWITCH:
      collect_locals(l, n->c.ifnode);
      break;
    case NODE_CASE:
      collect_locals(l, n->c.ifnode);
      break;
    case NODE_DEFAULT:
    case NODE_LABEL:
      collect_locals(l, n->c.ifnode);
      break;
    default:
      break;
    }
  }
}

static IrValue lower_logical(Lower *l, Node *node, int is_and) {
  IrValue lhs = lower_expr(l, node->e.lhs);
  IrBlock *rhs_b, *short_b, *merge_b, *rhs_pred, *short_pred;
  IrValue rhs, short_val, result;

  if (l->failed)
    return ir_none();
  if (lhs.type != IR_W && lhs.type != IR_L) {
    fail_at(l, node, "unsupported logical operand in IR lowering");
    return ir_none();
  }
  rhs_b = new_block(l);
  short_b = new_block(l);
  merge_b = new_block(l);
  if (!rhs_b || !short_b || !merge_b) {
    fail_at(l, node, "out of memory while lowering");
    return ir_none();
  }
  if (is_and) {
    if (l->cur->term == IR_OPEN && ir_jnz(l->cur, lhs, rhs_b, short_b) != 0) {
      fail_at(l, node, "cannot lower logical expression");
      return ir_none();
    }
  } else {
    if (l->cur->term == IR_OPEN && ir_jnz(l->cur, lhs, short_b, rhs_b) != 0) {
      fail_at(l, node, "cannot lower logical expression");
      return ir_none();
    }
  }

  l->cur = rhs_b;
  rhs = lower_expr(l, node->e.rhs);
  if (l->failed)
    return ir_none();
  rhs = to_bool(l, rhs, node->e.rhs);
  if (l->failed)
    return ir_none();
  emit_jmp(l, merge_b);
  rhs_pred = l->cur;

  /* Keep a materialized value in the short block so the phi sees a temp. */
  l->cur = short_b;
  short_val = ir_temp(l->fn, IR_W);
  if (ir_append(l->cur, IR_COPY, short_val, ir_imm(IR_W, is_and ? 0 : 1),
        ir_none()) != 0) {
    fail_at(l, node, "cannot lower logical expression");
    return ir_none();
  }
  emit_jmp(l, merge_b);
  short_pred = l->cur;

  l->cur = merge_b;
  result = ir_temp(l->fn, IR_W);
  {
    IrPhiArg args[2];
    args[0].block = rhs_pred;
    args[0].value = rhs;
    args[1].block = short_pred;
    args[1].value = short_val;
    if (ir_phi(l->cur, result, 2, args) != 0) {
      fail_at(l, node, "cannot lower logical expression");
      return ir_none();
    }
  }
  return result;
}

static IrOp op_for_name(const char *name) {
  if (!name) return IR_COPY;
  if (!strcmp(name, "add")) return IR_ADD;
  if (!strcmp(name, "sub")) return IR_SUB;
  if (!strcmp(name, "mul")) return IR_MUL;
  if (!strcmp(name, "div")) return IR_DIV;
  if (!strcmp(name, "mod")) return IR_REM;
  if (!strcmp(name, "udiv")) return IR_UDIV;
  if (!strcmp(name, "umod")) return IR_UREM;
  if (!strcmp(name, "and")) return IR_AND;
  if (!strcmp(name, "or")) return IR_OR;
  if (!strcmp(name, "xor")) return IR_XOR;
  if (!strcmp(name, "shl")) return IR_SHL;
  if (!strcmp(name, "shr")) return IR_SAR;
  if (!strcmp(name, "eq")) return IR_EQ;
  if (!strcmp(name, "ne")) return IR_NE;
  if (!strcmp(name, "lt")) return IR_LT;
  if (!strcmp(name, "le")) return IR_LE;
  if (!strcmp(name, "gt")) return IR_GT;
  if (!strcmp(name, "ge")) return IR_GE;
  return IR_COPY;
}

static int is_cmp_op(IrOp op) { return op >= IR_EQ && op <= IR_UGE; }
static int is_arith_op(IrOp op) { return op >= IR_ADD && op <= IR_SAR; }

static Type *common_type(Type *a, Type *b) {
  if (!a) return b;
  if (!b) return a;
  if (a->kind & TYPE_POINTER)
    return a;
  if (b->kind & TYPE_POINTER)
    return b;
  if (ir_type_of(a) == ir_type_of(b))
    return type_conv(a, b);
  return a->size >= b->size ? a : b;
}

static IrValue ptr_index(Lower *l, IrValue index, Type *ptr_type,
  const Node *where) {
  IrValue off;
  IrType it;
  int size = (ptr_type && ptr_type->ty_ptr) ? ptr_type->ty_ptr->size : 1;
  if (size <= 0)
    size = 1;
  if (index.type != IR_W && index.type != IR_L) {
    fail_at(l, where, "unsupported pointer offset type in IR lowering");
    return ir_none();
  }
  it = index.type;
  if (size != 1) {
    IrValue scaled = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_MUL, scaled, index, ir_imm(it, size)) != 0) {
      fail_at(l, where, "cannot scale pointer offset in IR lowering");
      return ir_none();
    }
    index = scaled;
  }
  if (index.type == IR_L) {
    off = ir_temp(l->fn, IR_PTR);
    if (ir_append(l->cur, IR_COPY, off, index, ir_none()) != 0) {
      fail_at(l, where, "cannot convert pointer offset in IR lowering");
      return ir_none();
    }
    return off;
  }
  off = ir_temp(l->fn, IR_PTR);
  if (ir_ext(l->cur, off, index, 0) != 0) {
    fail_at(l, where, "cannot extend pointer offset in IR lowering");
    return ir_none();
  }
  return off;
}

static IrValue lower_binary(Lower *l, Node *node) {
  const char *name = node->sem_op;
  IrValue lhs, rhs, res;
  IrOp op;
  Type *common;
  IrType rtype;

  if (name && (!strcmp(name, "logand") || !strcmp(name, "logor")))
    return lower_logical(l, node, !strcmp(name, "logand"));

  lhs = lower_expr(l, node->e.lhs);
  if (l->failed)
    return ir_none();
  rhs = lower_expr(l, node->e.rhs);
  if (l->failed)
    return ir_none();

  if (name && !strcmp(name, "comma"))
    return rhs;

  {
    Type *lt = node->e.lhs->type;
    Type *rt = node->e.rhs->type;
    if ((lt && (lt->kind & TYPE_POINTER)) &&
        (rt && (rt->kind & TYPE_POINTER)) && !strcmp(name, "sub")) {
      IrValue ll = ir_temp(l->fn, IR_L);
      IrValue rr = ir_temp(l->fn, IR_L);
      IrValue diff = ir_temp(l->fn, IR_L);
      int size = (lt->ty_ptr && lt->ty_ptr->size > 0) ? lt->ty_ptr->size : 1;
      if (lhs.type != IR_PTR || rhs.type != IR_PTR) {
        fail_at(l, node, "unsupported pointer subtraction in IR lowering");
        return ir_none();
      }
      if (ir_append(l->cur, IR_COPY, ll, lhs, ir_none()) != 0 ||
          ir_append(l->cur, IR_COPY, rr, rhs, ir_none()) != 0 ||
          ir_append(l->cur, IR_SUB, diff, ll, rr) != 0) {
        fail_at(l, node, "cannot lower pointer subtraction");
        return ir_none();
      }
      if (size != 1) {
        IrValue quot = ir_temp(l->fn, IR_L);
        if (ir_append(l->cur, IR_DIV, quot, diff, ir_imm(IR_L, size)) != 0) {
          fail_at(l, node, "cannot lower pointer subtraction");
          return ir_none();
        }
        diff = quot;
      }
      return diff;
    }
    if ((lt && (lt->kind & TYPE_POINTER)) && TYPE_IS_INTEGER(rt) &&
        (!strcmp(name, "add") || !strcmp(name, "sub"))) {
      IrValue off = ptr_index(l, rhs, lt, node->e.rhs);
      IrValue dest = ir_temp(l->fn, IR_PTR);
      if (l->failed)
        return ir_none();
      if (lhs.type != IR_PTR) {
        fail_at(l, node->e.lhs, "unsupported pointer operand in IR lowering");
        return ir_none();
      }
      if (ir_append(l->cur, !strcmp(name, "sub") ? IR_SUB : IR_ADD, dest,
            lhs, off) != 0) {
        fail_at(l, node, "cannot lower pointer arithmetic");
        return ir_none();
      }
      return dest;
    }
    if ((rt && (rt->kind & TYPE_POINTER)) && TYPE_IS_INTEGER(lt) &&
        !strcmp(name, "add")) {
      IrValue off = ptr_index(l, lhs, rt, node->e.lhs);
      IrValue dest = ir_temp(l->fn, IR_PTR);
      if (l->failed)
        return ir_none();
      if (rhs.type != IR_PTR) {
        fail_at(l, node->e.rhs, "unsupported pointer operand in IR lowering");
        return ir_none();
      }
      if (ir_append(l->cur, IR_ADD, dest, rhs, off) != 0) {
        fail_at(l, node, "cannot lower pointer arithmetic");
        return ir_none();
      }
      return dest;
    }
  }

  op = op_for_name(name);
  if (op == IR_COPY) {
    fail_at(l, node, "unsupported binary operator in IR lowering");
    return ir_none();
  }
  if (is_cmp_op(op)) {
    common = common_type(node->e.lhs->type, node->e.rhs->type);
    lhs = convert_value(l, lhs, common, node->e.lhs);
    rhs = convert_value(l, rhs, common, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (common && type_isunsign(common)) {
      if (op == IR_LT) op = IR_ULT;
      else if (op == IR_LE) op = IR_ULE;
      else if (op == IR_GT) op = IR_UGT;
      else if (op == IR_GE) op = IR_UGE;
    }
    rtype = IR_W;
  } else if (!strcmp(name, "shl") || !strcmp(name, "shr")) {
    common = node->e.lhs->type;
    lhs = convert_value(l, lhs, common, node->e.lhs);
    rhs = convert_value(l, rhs, node->e.lhs->type, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (!strcmp(name, "shr") && common && type_isunsign(common))
      op = IR_SHR;
    rtype = ir_type_of(common);
  } else {
    common = node->type;
    lhs = convert_value(l, lhs, common, node->e.lhs);
    rhs = convert_value(l, rhs, common, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (common && type_isunsign(common)) {
      if (op == IR_DIV) op = IR_UDIV;
      else if (op == IR_REM) op = IR_UREM;
    }
    rtype = ir_type_of(node->type);
  }
  if (!is_cmp_op(op) && !is_arith_op(op)) {
    fail_at(l, node, "unsupported binary operator in IR lowering");
    return ir_none();
  }
  res = ir_temp(l->fn, rtype);
  if (ir_append(l->cur, op, res, lhs, rhs) != 0) {
    fail_at(l, node, "cannot lower binary expression");
    return ir_none();
  }
  return res;
}

static void local_static_name(Lower *l, const Symbol *sym, char *buf,
  size_t cap) {
  snprintf(buf, cap, ".ls.%s.%d", l->fn ? l->fn->name : "g",
    sym && sym->id ? sym->id : 0);
}

static IrValue lower_lvalue_addr(Lower *l, Node *node, Type **type_out,
  int *binding_out);

static Field *lower_find_field(Type *comp, const Token *member,
  int *offset_out) {
  if (!comp || !(comp->kind & (TYPE_STRUCT | TYPE_UNION)) || !member ||
      !member->spelling)
    return NULL;
  for (Field *f = comp->ty_comp.fields; f; f = f->next) {
    if (f->name && f->name->spelling &&
        strcmp(f->name->spelling, member->spelling) == 0) {
      if (offset_out)
        *offset_out += f->offset;
      return f;
    }
    if (!f->name && f->type &&
        (f->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
      int nested = 0;
      Field *found = lower_find_field(f->type, member, &nested);
      if (found) {
        if (offset_out)
          *offset_out += f->offset + nested;
        return found;
      }
    }
  }
  return NULL;
}

static int lower_convert_ir(Lower *l, IrValue v, IrType want, Node *at,
  IrValue *out) {
  if (v.type == want) {
    *out = v;
    return 0;
  }
  if (want == IR_W && (v.type == IR_L || v.type == IR_PTR)) {
    IrValue d = ir_temp(l->fn, IR_W);
    if (ir_trunc(l->cur, d, v) != 0) {
      fail_at(l, at, "cannot lower value conversion");
      return -1;
    }
    *out = d;
    return 0;
  }
  if ((want == IR_L || want == IR_PTR) && v.type == IR_W) {
    IrValue d = ir_temp(l->fn, want);
    if (ir_ext(l->cur, d, v, 0) != 0) {
      fail_at(l, at, "cannot lower value conversion");
      return -1;
    }
    *out = d;
    return 0;
  }
  if ((want == IR_L || want == IR_PTR) &&
      (v.type == IR_L || v.type == IR_PTR)) {
    IrValue d = ir_temp(l->fn, want);
    if (ir_append(l->cur, IR_COPY, d, v, ir_none()) != 0) {
      fail_at(l, at, "cannot lower value conversion");
      return -1;
    }
    *out = d;
    return 0;
  }
  fail_at(l, at, "unsupported value conversion in IR lowering");
  return -1;
}

static IrValue lower_access_addr(Lower *l, Node *node) {
  int arrow = node->access.op && node->access.op->spelling &&
    strcmp(node->access.op->spelling, "->") == 0;
  Type *comp = NULL;
  IrValue base;
  Field *field;
  if (arrow) {
    Type *ot = node->access.object ? node->access.object->type : NULL;
    base = lower_expr(l, node->access.object);
    if (l->failed)
      return ir_none();
    if (!ot || !(ot->kind & TYPE_POINTER) || !ot->ty_ptr) {
      fail_at(l, node, "member access '->' requires pointer to struct");
      return ir_none();
    }
    comp = ot->ty_ptr;
  } else {
    Type *ot = NULL;
    base = lower_lvalue_addr(l, node->access.object, &ot, NULL);
    if (l->failed)
      return ir_none();
    comp = ot;
  }
  {
    int field_offset = 0;
    field = lower_find_field(comp, node->access.member, &field_offset);
    if (!field) {
      fail_at(l, node, "member not found in IR lowering");
      return ir_none();
    }
    if (field_offset != 0) {
      IrType bt = base.type;
      IrValue off, dest;
      if (bt != IR_PTR && bt != IR_L) {
        fail_at(l, node, "unsupported member base pointer type");
        return ir_none();
      }
      off = ir_imm(bt, field_offset);
    dest = ir_temp(l->fn, bt);
    if (ir_append(l->cur, IR_ADD, dest, base, off) != 0) {
      fail_at(l, node, "cannot lower member address");
      return ir_none();
    }
      base = dest;
    }
  }
  return base;
}

static IrValue lower_subscript_addr(Lower *l, Node *node) {
  Type *lty = node->e.lhs ? node->e.lhs->type : NULL;
  Type *elem = NULL;
  IrValue base, idx, cidx, off, addr;
  IrType pt;
  int esize;
  if (lty && (lty->kind & TYPE_ARRAY)) {
    Type *arrt = NULL;
    base = lower_lvalue_addr(l, node->e.lhs, &arrt, NULL);
    if (l->failed)
      return ir_none();
    if (!arrt || !(arrt->kind & TYPE_ARRAY) || !arrt->ty_array.atype) {
      fail_at(l, node, "invalid array operand in IR lowering");
      return ir_none();
    }
    elem = arrt->ty_array.atype;
  } else if (lty && (lty->kind & TYPE_POINTER) && lty->ty_ptr) {
    base = lower_expr(l, node->e.lhs);
    if (l->failed)
      return ir_none();
    elem = lty->ty_ptr;
  } else {
    fail_at(l, node, "unsupported subscript operand in IR lowering");
    return ir_none();
  }
  idx = lower_expr(l, node->e.rhs);
  if (l->failed)
    return ir_none();
  pt = base.type;
  if (pt != IR_PTR && pt != IR_L && pt != IR_W) {
    fail_at(l, node, "unsupported subscript base type in IR lowering");
    return ir_none();
  }
  if (lower_convert_ir(l, idx, pt, node, &cidx) != 0)
    return ir_none();
  esize = (elem && elem->size > 0) ? elem->size : 1;
  off = ir_temp(l->fn, pt);
  if (ir_append(l->cur, IR_MUL, off, cidx, ir_imm(pt, esize)) != 0) {
    fail_at(l, node, "cannot lower subscript scaling");
    return ir_none();
  }
  addr = ir_temp(l->fn, pt);
  if (ir_append(l->cur, IR_ADD, addr, base, off) != 0) {
    fail_at(l, node, "cannot lower subscript address");
    return ir_none();
  }
  return addr;
}

static IrValue lower_lvalue_addr(Lower *l, Node *node, Type **type_out,
  int *binding_out) {
  if (node && node->kind == NODE_UNARY && node->sem_op &&
      !strcmp(node->sem_op, "deref")) {
    IrValue p = lower_expr(l, node->e.lhs);
    if (l->failed)
      return ir_none();
    if (p.type != IR_PTR && p.type != IR_L) {
      fail_at(l, node, "unsupported dereference in IR lowering");
      return ir_none();
    }
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = 0;
    return p;
  }
  if (node && node->kind == NODE_SUBSCRIPT) {
    IrValue addr = lower_subscript_addr(l, node);
    if (l->failed)
      return ir_none();
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = 0;
    return addr;
  }
  if (node && node->kind == NODE_ACCESS) {
    IrValue addr = lower_access_addr(l, node);
    if (l->failed)
      return ir_none();
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = 0;
    return addr;
  }
  if (!node || node->kind != NODE_IDENT || !node->symbol ||
      node->symbol->kind != SYMBOL_OBJECT) {
    fail_at(l, node, "unsupported assignment target in IR lowering");
    return ir_none();
  }
  int id = node->symbol->id ? node->symbol->id : node->binding_id;
  IrValue addr;
  if (node->symbol->duration == SYMBOL_DURATION_AUTOMATIC &&
      slot_find(l, id, &addr)) {
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = id;
    return addr;
  }
  if (node->symbol->linkage != SYMBOL_LINKAGE_NONE &&
      node->symbol->ident && node->symbol->ident->spelling) {
    addr = ir_global(node->symbol->ident->spelling, IR_PTR);
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = 0;
    return addr;
  }
  if (node->symbol->duration == SYMBOL_DURATION_STATIC) {
    char name[128];
    const char *owned;
    local_static_name(l, node->symbol, name, sizeof name);
    owned = ir_data_lookup(l->module, name);
    if (owned) {
      addr = ir_global(owned, IR_PTR);
      if (type_out)
        *type_out = node->type;
      if (binding_out)
        *binding_out = 0;
      return addr;
    }
  }
  fail_at(l, node, "unsupported non-local variable in IR lowering");
  return ir_none();
}

static IrValue lower_assignment(Lower *l, Node *node) {
  const char *op = node->sem_op;
  Type *lhs_type;
  IrValue addr, rhs, old, result;
  IrOp bop = IR_COPY;
  int postfix = 0;

  addr = lower_lvalue_addr(l, node->e.lhs, &lhs_type, NULL);
  if (l->failed)
    return ir_none();

  if (!strcmp(op, "assign")) {
    rhs = lower_expr(l, node->e.rhs);
    if (l->failed)
      return ir_none();
    rhs = convert_value(l, rhs, lhs_type, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (ir_store(l->cur, rhs, addr) != 0) {
      fail_at(l, node, "cannot lower assignment");
      return ir_none();
    }
    return rhs;
  }

  if (!strcmp(op, "inc") || !strcmp(op, "dec")) {
    IrType it = ir_type_of(lhs_type);
    old = ir_temp(l->fn, it);
    if (ir_load(l->cur, old, addr) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    result = ir_temp(l->fn, it);
    bop = !strcmp(op, "inc") ? IR_ADD : IR_SUB;
    if (ir_append(l->cur, bop, result, old, ir_imm(it, 1)) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    if (ir_store(l->cur, result, addr) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    return postfix ? old : result;
  }

  if (op && !strcmp(op, "add_assign")) bop = IR_ADD;
  else if (op && !strcmp(op, "sub_assign")) bop = IR_SUB;
  else if (op && !strcmp(op, "mul_assign")) bop = IR_MUL;
  else if (op && !strcmp(op, "div_assign")) bop = IR_DIV;
  else if (op && !strcmp(op, "mod_assign")) bop = IR_REM;
  else if (op && !strcmp(op, "shl_assign")) bop = IR_SHL;
  else if (op && !strcmp(op, "shr_assign")) bop = IR_SAR;
  else if (op && !strcmp(op, "and_assign")) bop = IR_AND;
  else if (op && !strcmp(op, "or_assign")) bop = IR_OR;
  else if (op && !strcmp(op, "xor_assign")) bop = IR_XOR;
  else {
    fail_at(l, node, "unsupported assignment operator in IR lowering");
    return ir_none();
  }
  old = ir_temp(l->fn, ir_type_of(lhs_type));
  if (ir_load(l->cur, old, addr) != 0) {
    fail_at(l, node, "cannot lower compound assignment");
    return ir_none();
  }
  rhs = lower_expr(l, node->e.rhs);
  if (l->failed)
    return ir_none();
  rhs = convert_value(l, rhs, lhs_type, node->e.rhs);
  if (l->failed)
    return ir_none();
  if (lhs_type && type_isunsign(lhs_type)) {
    if (bop == IR_DIV) bop = IR_UDIV;
    else if (bop == IR_REM) bop = IR_UREM;
    else if (bop == IR_SAR) bop = IR_SHR;
  }
  result = ir_temp(l->fn, ir_type_of(lhs_type));
  if (ir_append(l->cur, bop, result, old, rhs) != 0) {
    fail_at(l, node, "cannot lower compound assignment");
    return ir_none();
  }
  if (ir_store(l->cur, result, addr) != 0) {
    fail_at(l, node, "cannot lower compound assignment");
    return ir_none();
  }
  return result;
}

static IrValue lower_unary(Lower *l, Node *node) {
  const char *op = node->sem_op;
  IrValue v, res, zero;
  IrType it;

  if (op && !strcmp(op, "addr")) {
    Type *lt = NULL;
    return lower_lvalue_addr(l, node->e.lhs, &lt, NULL);
  }
  if (op && !strcmp(op, "deref")) {
    Type *lt = NULL;
    IrValue addr = lower_lvalue_addr(l, node, &lt, NULL);
    if (l->failed)
      return ir_none();
    res = ir_temp(l->fn, ir_type_of(node->type));
    if (ir_load(l->cur, res, addr) != 0) {
      fail_at(l, node, "cannot lower pointer dereference");
      return ir_none();
    }
    return res;
  }

  if (op && (!strcmp(op, "inc") || !strcmp(op, "dec"))) {
    /* NODE_POSTFIX and prefix share the name; assignment lowering handles
       the load/store pair and the postfix result selection below. */
    Type *lhs_type;
    IrValue addr, old, neu;
    IrValue step;
    int postfix = (node->kind == NODE_POSTFIX);
    long delta = 1;
    addr = lower_lvalue_addr(l, node->e.lhs, &lhs_type, NULL);
    if (l->failed)
      return ir_none();
    it = ir_type_of(lhs_type);
    if (lhs_type && (lhs_type->kind & TYPE_POINTER)) {
      delta = lhs_type->ty_ptr && lhs_type->ty_ptr->size > 0
        ? lhs_type->ty_ptr->size : 1;
    }
    old = ir_temp(l->fn, it);
    if (ir_load(l->cur, old, addr) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    neu = ir_temp(l->fn, it);
    if (it == IR_PTR)
      step = ir_imm(IR_PTR, delta);
    else
      step = ir_imm(it, delta);
    if (ir_append(l->cur, !strcmp(op, "inc") ? IR_ADD : IR_SUB, neu, old,
          step) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    if (ir_store(l->cur, neu, addr) != 0) {
      fail_at(l, node, "cannot lower increment");
      return ir_none();
    }
    return postfix ? old : neu;
  }

  v = lower_expr(l, node->e.lhs);
  if (l->failed)
    return ir_none();
  if (!op)
    return v;
  if (!strcmp(op, "pos"))
    return v;
  it = ir_type_of(node->type);
  if (!strcmp(op, "neg")) {
    v = convert_value(l, v, node->type, node);
    if (l->failed)
      return ir_none();
    res = ir_temp(l->fn, it);
    if (ir_neg(l->cur, res, v) != 0) {
      fail_at(l, node, "cannot lower unary minus");
      return ir_none();
    }
    return res;
  }
  if (!strcmp(op, "bitnot")) {
    v = convert_value(l, v, node->type, node);
    if (l->failed)
      return ir_none();
    res = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_XOR, res, v, ir_imm(it, -1)) != 0) {
      fail_at(l, node, "cannot lower bitwise complement");
      return ir_none();
    }
    return res;
  }
  if (!strcmp(op, "lognot")) {
    res = ir_temp(l->fn, IR_W);
    zero = ir_imm(v.type, 0);
    if (ir_append(l->cur, IR_EQ, res, v, zero) != 0) {
      fail_at(l, node, "cannot lower logical not");
      return ir_none();
    }
    return res;
  }
  fail_at(l, node, "unsupported unary operator in IR lowering");
  return ir_none();
}

static IrValue lower_ternary(Lower *l, Node *node) {
  IrValue cond = lower_expr(l, node->c.cond);
  IrBlock *then_b = new_block(l), *else_b = new_block(l), *merge_b = new_block(l);
  IrBlock *then_pred, *else_pred;
  IrValue tv, ev, result;
  Type *rt = node->type;

  if (l->failed)
    return ir_none();
  if (!then_b || !else_b || !merge_b) {
    fail_at(l, node, "out of memory while lowering");
    return ir_none();
  }
  cond = to_bool(l, cond, node->c.cond);
  if (l->failed)
    return ir_none();
  if (l->cur->term == IR_OPEN &&
      ir_jnz(l->cur, cond, then_b, else_b) != 0) {
    fail_at(l, node, "cannot lower conditional expression");
    return ir_none();
  }

  l->cur = then_b;
  tv = lower_expr(l, node->c.ifnode);
  if (l->failed)
    return ir_none();
  tv = convert_value(l, tv, rt, node->c.ifnode);
  if (l->failed)
    return ir_none();
  emit_jmp(l, merge_b);
  then_pred = l->cur;

  l->cur = else_b;
  ev = lower_expr(l, node->c.elnode);
  if (l->failed)
    return ir_none();
  ev = convert_value(l, ev, rt, node->c.elnode);
  if (l->failed)
    return ir_none();
  emit_jmp(l, merge_b);
  else_pred = l->cur;

  l->cur = merge_b;
  result = ir_temp(l->fn, ir_type_of(rt));
  {
    IrPhiArg args[2];
    args[0].block = then_pred;
    args[0].value = tv;
    args[1].block = else_pred;
    args[1].value = ev;
    if (ir_phi(l->cur, result, 2, args) != 0) {
      fail_at(l, node, "cannot lower conditional expression");
      return ir_none();
    }
  }
  return result;
}

static IrValue lower_string(Lower *l, Node *node) {
  const Token *tok = node->v.value;
  const char *s = (tok && tok->spelling) ? tok->spelling : "\"\"";
  size_t n = strlen(s);
  char *buf;
  size_t out = 0;
  const char *name;

  if (n < 2 || s[0] != '"' || s[n - 1] != '"') {
    fail_at(l, node, "invalid string literal in IR lowering");
    return ir_none();
  }
  buf = (char *)malloc(n + 1);
  if (!buf) {
    fail_at(l, node, "out of memory while lowering string");
    return ir_none();
  }
  for (size_t k = 1; k + 1 < n; k++) {
    char c = s[k];
    if (c == '\\' && k + 2 < n) {
      char e = s[++k];
      switch (e) {
      case 'n': c = '\n'; break;
      case 't': c = '\t'; break;
      case 'r': c = '\r'; break;
      case '0': c = '\0'; break;
      case '\\': c = '\\'; break;
      case '"': c = '"'; break;
      case '\'': c = '\''; break;
      default: c = e; break;
      }
    }
    buf[out++] = c;
  }
  buf[out++] = '\0';
  name = ir_data_string(l->module, buf, out);
  free(buf);
  if (!name) {
    fail_at(l, node, "out of memory while lowering string");
    return ir_none();
  }
  return ir_global(name, IR_PTR);
}

static IrValue lower_call(Lower *l, Node *node) {
  Node *arg;
  size_t nargs = 0, k = 0;
  IrValue *vals = NULL;
  IrType rtype;
  IrValue result = ir_none();
  Type *ftype = node->f.name ? node->f.name->type : NULL;
  const char *callee;

  if (!ftype || !(ftype->kind & TYPE_FUNCTION)) {
    fail_at(l, node, "called object is not a function in IR lowering");
    return ir_none();
  }
  for (arg = node->f.args; arg; arg = arg->next)
    nargs++;
  if (nargs) {
    vals = (IrValue *)calloc(nargs, sizeof *vals);
    if (!vals) {
      fail_at(l, node, "out of memory while lowering call");
      return ir_none();
    }
  }
  for (arg = node->f.args; arg; arg = arg->next, k++) {
    IrValue v = lower_expr(l, arg);
    if (l->failed) {
      free(vals);
      return ir_none();
    }
    if (ftype->ty_func.has_prototype && (int)k < ftype->param_count)
      v = convert_value(l, v, ftype->param_types[k], arg);
    else if (v.type == IR_W || v.type == IR_L || v.type == IR_PTR)
      v = v;
    if (l->failed) {
      free(vals);
      return ir_none();
    }
    vals[k] = v;
  }
  callee = (node->f.name->symbol && node->f.name->symbol->ident)
    ? node->f.name->symbol->ident->spelling
    : (node->f.name->ident.name ? node->f.name->ident.name->spelling : NULL);
  if (!callee) {
    free(vals);
    fail_at(l, node, "cannot resolve callee name in IR lowering");
    return ir_none();
  }
  rtype = ir_type_of(node->type);
  if (rtype == IR_VOID) {
    result = ir_none();
  } else if (rtype == IR_W || rtype == IR_L || rtype == IR_PTR) {
    result = ir_temp(l->fn, rtype);
  } else {
    free(vals);
    fail_at(l, node, "unsupported call result type in IR lowering");
    return ir_none();
  }
  if (ir_call(l->cur, result, callee, nargs, vals) != 0) {
    free(vals);
    fail_at(l, node, "cannot lower function call");
    return ir_none();
  }
  free(vals);
  return result;
}

static IrValue lower_expr(Lower *l, Node *node) {
  if (!node || l->failed)
    return ir_none();
  switch (node->kind) {
  case NODE_CONST: {
    int64_t v;
    IrType it;
    if (parse_int_literal(node->v.value ? node->v.value->spelling : NULL, &v) != 0) {
      fail_at(l, node, "unsupported constant in IR lowering");
      return ir_none();
    }
    it = ir_type_of(node->type);
    if (it != IR_W && it != IR_L && it != IR_PTR) {
      fail_at(l, node, "unsupported constant type in IR lowering");
      return ir_none();
    }
    if (it == IR_W)
      v = (int32_t)v;
    return ir_imm(it, v);
  }
  case NODE_STRING:
    return lower_string(l, node);
  case NODE_IDENT: {
    IrValue addr, val;
    int id;
    if (node->sem_flags & SEM_DESIGNATOR) {
      fail_at(l, node, "function designator used as a value in IR lowering");
      return ir_none();
    }
    if (!node->symbol) {
      fail_at(l, node, "unresolved identifier in IR lowering");
      return ir_none();
    }
    if (node->symbol->is_enum_const) {
      return ir_imm(IR_W, (int32_t)node->symbol->enum_value);
    }
    if (node->symbol->kind != SYMBOL_OBJECT) {
      fail_at(l, node, "unsupported object reference in IR lowering");
      return ir_none();
    }
    id = node->symbol->id ? node->symbol->id : node->binding_id;
    if (node->symbol->duration == SYMBOL_DURATION_AUTOMATIC &&
        slot_find(l, id, &addr)) {
      /* local stack slot */
    } else if (node->symbol->linkage != SYMBOL_LINKAGE_NONE &&
               node->symbol->ident && node->symbol->ident->spelling) {
      addr = ir_global(node->symbol->ident->spelling, IR_PTR);
    } else if (node->symbol->duration == SYMBOL_DURATION_STATIC) {
      char name[128];
      const char *owned;
      local_static_name(l, node->symbol, name, sizeof name);
      owned = ir_data_lookup(l->module, name);
      if (!owned) {
        fail_at(l, node, "local static has no data definition in IR lowering");
        return ir_none();
      }
      addr = ir_global(owned, IR_PTR);
    } else {
      fail_at(l, node, "local variable has no stack slot in IR lowering");
      return ir_none();
    }
    val = ir_temp(l->fn, ir_type_of(node->type));
    if (ir_load(l->cur, val, addr) != 0) {
      fail_at(l, node, "cannot lower variable load");
      return ir_none();
    }
    return val;
  }
  case NODE_BINARY:
    return lower_binary(l, node);
  case NODE_ACCESS:
  case NODE_SUBSCRIPT: {
    Type *t = node->type;
    IrValue addr, val;
    IrType it;
    addr = lower_lvalue_addr(l, node, NULL, NULL);
    if (l->failed)
      return ir_none();
    if (t && (t->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION)))
      return addr;
    it = ir_type_of(t);
    if (it != IR_W && it != IR_L && it != IR_PTR) {
      fail_at(l, node, "unsupported member/element type in IR lowering");
      return ir_none();
    }
    val = ir_temp(l->fn, it);
    if (ir_load(l->cur, val, addr) != 0) {
      fail_at(l, node, "cannot lower member/element load");
      return ir_none();
    }
    return val;
  }
  case NODE_UNARY:
  case NODE_POSTFIX:
    return lower_unary(l, node);
  case NODE_ASSIGN:
    return lower_assignment(l, node);
  case NODE_TERNARY:
    return lower_ternary(l, node);
  case NODE_CALL:
    return lower_call(l, node);
  case NODE_SIZEOF: {
    Type *t = node->operand_type;
    int size;
    IrType it;
    if (!t && node->e.lhs)
      t = node->e.lhs->type;
    if (!t) {
      fail_at(l, node, "cannot size operand in IR lowering");
      return ir_none();
    }
    size = t->size;
    it = ir_type_of(node->type);
    if (it == IR_INVALID) it = IR_L;
    return ir_imm(it, size);
  }
  case NODE_TYPECAST: {
    /* Casts are rejected by the present checker, but keep a direct lowering
       for integer-to-integer casts once the checker admits them. */
    IrValue v = lower_expr(l, node->e.lhs);
    if (l->failed)
      return ir_none();
    return convert_value(l, v, node->type, node);
  }
  default:
    fail_at(l, node, "unsupported expression in IR lowering");
    return ir_none();
  }
}

static void lower_object(Lower *l, Node *n) {
  if (n->kind != NODE_OBJECT)
    return;
  if (!n->symbol) {
    fail_at(l, n, "declaration has no symbol in IR lowering");
    return;
  }
  if (n->symbol->duration != SYMBOL_DURATION_AUTOMATIC) {
    if (n->symbol->linkage != SYMBOL_LINKAGE_NONE)
      return; /* block-scope extern declaration: no runtime action */
    {
      char name[128];
      const char *owned;
      IrType gt = ir_type_of(n->type);
      int width;
      int64_t init = 0;
      if (gt != IR_W && gt != IR_L && gt != IR_PTR) {
        fail_at(l, n, "unsupported static local type in IR lowering");
        return;
      }
      width = gt == IR_W ? 4 : 8;
      if (n->decl.init && eval_const_int(n->decl.init, &init) != 0) {
        fail_at(l, n,
          "initializer for static local is not a constant in IR lowering");
        return;
      }
      if (width == 4)
        init = (int32_t)init;
      local_static_name(l, n->symbol, name, sizeof name);
      owned = ir_data_lookup(l->module, name);
      if (!owned) {
        if (ir_data_scalar(l->module, name, width, init) != 0) {
          fail_at(l, n, "cannot define static local in IR lowering");
          return;
        }
      }
    }
    return;
  }
  int id = n->symbol->id ? n->symbol->id : n->binding_id;
  IrValue addr;
  if (!slot_find(l, id, &addr)) {
    fail_at(l, n, "local variable has no stack slot in IR lowering");
    return;
  }
  if (n->decl.init) {
    IrValue v = lower_expr(l, n->decl.init);
    if (l->failed)
      return;
    v = convert_value(l, v, n->type, n->decl.init);
    if (l->failed)
      return;
    if (ir_store(l->cur, v, addr) != 0) {
      fail_at(l, n, "cannot lower local initializer");
      return;
    }
  }
}

static void lower_decl_chain(Lower *l, Node *node) {
  Node *n;
  for (n = node; n && !l->failed; n = n->next) {
    if (n->kind != NODE_OBJECT)
      break;
    lower_object(l, n);
  }
}

static int switch_add_case(Lower *l, SwitchCtx *ctx, Node *node) {
  if (ctx->count == ctx->cap) {
    size_t cap = ctx->cap ? ctx->cap * 2 : 8;
    CaseEnt *grown = (CaseEnt *)realloc(ctx->cases, cap * sizeof *grown);
    if (!grown) {
      fail_at(l, node, "out of memory while lowering switch");
      return -1;
    }
    ctx->cases = grown;
    ctx->cap = cap;
  }
  IrBlock *b = new_block(l);
  if (!b) {
    fail_at(l, node, "out of memory while lowering switch");
    return -1;
  }
  ctx->cases[ctx->count++] = (CaseEnt){node, b};
  return 0;
}

static void collect_switch_cases(Lower *l, SwitchCtx *ctx, Node *node) {
  Node *n;
  if (!node || l->failed)
    return;
  for (n = node; n && !l->failed; n = n->next) {
    switch (n->kind) {
    case NODE_CASE:
    case NODE_DEFAULT:
      if (switch_add_case(l, ctx, n) != 0)
        return;
      collect_switch_cases(l, ctx, n->c.ifnode);
      break;
    case NODE_BLOCK:
    case NODE_LABEL:
      collect_switch_cases(l, ctx, n->c.ifnode);
      break;
    default:
      break;
    }
  }
}

static CaseEnt *switch_find_case(SwitchCtx *ctx, Node *node) {
  for (size_t k = 0; k < ctx->count; k++)
    if (ctx->cases[k].node == node)
      return &ctx->cases[k];
  return NULL;
}

static void lower_switch(Lower *l, Node *node) {
  SwitchCtx ctx;
  IrValue cond;
  IrBlock *end_b, *default_b = NULL;
  Node *n;

  memset(&ctx, 0, sizeof ctx);
  cond = lower_expr(l, node->c.cond);
  if (l->failed)
    return;
  if (cond.type != IR_W && cond.type != IR_L) {
    fail_at(l, node, "unsupported switch condition in IR lowering");
    return;
  }
  collect_switch_cases(l, &ctx, node->c.ifnode);
  if (l->failed) {
    free(ctx.cases);
    return;
  }
  for (size_t k = 0; k < ctx.count; k++)
    if (ctx.cases[k].node->kind == NODE_DEFAULT)
      default_b = ctx.cases[k].block;
  end_b = new_block(l);
  if (!end_b) {
    fail_at(l, node, "out of memory while lowering switch");
    free(ctx.cases);
    return;
  }

  for (size_t k = 0; k < ctx.count && !l->failed; k++) {
    Node *cn = ctx.cases[k].node;
    int64_t cv;
    IrValue cvv, cmp;
    IrBlock *next_b;
    if (cn->kind == NODE_DEFAULT)
      continue;
    if (eval_const_int(cn->c.cond, &cv) != 0) {
      fail_at(l, cn, "unsupported case value in IR lowering");
      break;
    }
    cvv = ir_imm(cond.type, cv);
    cmp = ir_temp(l->fn, IR_W);
    next_b = new_block(l);
    if (!next_b) {
      fail_at(l, cn, "out of memory while lowering switch");
      break;
    }
    if (ir_append(l->cur, IR_EQ, cmp, cond, cvv) != 0 ||
        ir_jnz(l->cur, cmp, ctx.cases[k].block, next_b) != 0) {
      fail_at(l, cn, "cannot lower switch dispatch");
      break;
    }
    l->cur = next_b;
  }
  if (!l->failed && l->cur->term == IR_OPEN)
    ir_jmp(l->cur, default_b ? default_b : end_b);

  if (!l->failed) {
    l->switches[l->switch_depth++] = &ctx;
    l->breaks[l->break_depth++] = end_b;
    if (node->c.ifnode && node->c.ifnode->kind == NODE_BLOCK) {
      for (n = node->c.ifnode->c.ifnode; n && !l->failed; n = n->next) {
        if (l->cur->term != IR_OPEN && n->kind != NODE_CASE &&
            n->kind != NODE_DEFAULT && n->kind != NODE_LABEL)
          continue;
        lower_stmt(l, n);
      }
    } else if (node->c.ifnode) {
      lower_stmt(l, node->c.ifnode);
    }
    if (!l->failed && l->cur->term == IR_OPEN)
      ir_jmp(l->cur, end_b);
    l->break_depth--;
    l->switch_depth--;
  }
  free(ctx.cases);
  if (!l->failed)
    l->cur = end_b;
}

static void lower_stmt(Lower *l, Node *node) {
  if (!node || l->failed)
    return;

  switch (node->kind) {
  case NODE_NULL:
    return;
  case NODE_BLOCK:
    lower_stmt_list(l, node->c.ifnode);
    return;
  case NODE_EXPR: {
    IrValue v = lower_expr(l, node->c.cond);
    (void)v;
    return;
  }
  case NODE_RETURN: {
    if (node->c.cond) {
      IrValue v = lower_expr(l, node->c.cond);
      if (l->failed)
        return;
      v = convert_value(l, v, l->return_type, node->c.cond);
      if (l->failed)
        return;
      if (ir_ret(l->cur, v) != 0)
        fail_at(l, node, "cannot lower return statement");
    } else {
      if (ir_ret(l->cur, ir_none()) != 0)
        fail_at(l, node, "cannot lower return statement");
    }
    return;
  }
  case NODE_OBJECT:
    if (node->storage_class == 3)
      return;
    lower_object(l, node);
    return;
  case NODE_IF: {
    IrValue cond = lower_expr(l, node->c.cond);
    IrBlock *then_b = new_block(l);
    IrBlock *else_b = node->c.elnode ? new_block(l) : NULL;
    IrBlock *merge_b = new_block(l);
    if (l->failed)
      return;
    if (!then_b || !merge_b || (node->c.elnode && !else_b)) {
      fail_at(l, node, "out of memory while lowering if statement");
      return;
    }
    cond = to_bool(l, cond, node->c.cond);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN &&
        ir_jnz(l->cur, cond, then_b, else_b ? else_b : merge_b) != 0) {
      fail_at(l, node, "cannot lower if condition");
      return;
    }
    l->cur = then_b;
    lower_stmt(l, node->c.ifnode);
    if (l->cur->term == IR_OPEN)
      emit_jmp(l, merge_b);
    if (else_b) {
      l->cur = else_b;
      lower_stmt(l, node->c.elnode);
      if (l->cur->term == IR_OPEN)
        emit_jmp(l, merge_b);
    }
    l->cur = merge_b;
    return;
  }
  case NODE_WHILE: {
    IrBlock *cond_b = new_block(l), *body_b = new_block(l), *end_b = new_block(l);
    if (!cond_b || !body_b || !end_b) {
      fail_at(l, node, "out of memory while lowering while statement");
      return;
    }
    emit_jmp(l, cond_b);
    l->cur = cond_b;
    IrValue cond = lower_expr(l, node->c.cond);
    if (l->failed)
      return;
    cond = to_bool(l, cond, node->c.cond);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN &&
        ir_jnz(l->cur, cond, body_b, end_b) != 0) {
      fail_at(l, node, "cannot lower while condition");
      return;
    }
    l->breaks[l->break_depth++] = end_b;
    l->continues[l->continue_depth++] = cond_b;
    l->cur = body_b;
    lower_stmt(l, node->c.ifnode);
    if (!l->failed && l->cur->term == IR_OPEN)
      emit_jmp(l, cond_b);
    l->break_depth--;
    l->continue_depth--;
    l->cur = end_b;
    return;
  }
  case NODE_DO: {
    IrBlock *body_b = new_block(l), *cond_b = new_block(l), *end_b = new_block(l);
    if (!body_b || !cond_b || !end_b) {
      fail_at(l, node, "out of memory while lowering do statement");
      return;
    }
    emit_jmp(l, body_b);
    l->breaks[l->break_depth++] = end_b;
    l->continues[l->continue_depth++] = cond_b;
    l->cur = body_b;
    lower_stmt(l, node->c.ifnode);
    if (!l->failed && l->cur->term == IR_OPEN)
      emit_jmp(l, cond_b);
    l->break_depth--;
    l->continue_depth--;
    if (l->failed)
      return;
    l->cur = cond_b;
    IrValue cond = lower_expr(l, node->c.cond);
    if (l->failed)
      return;
    cond = to_bool(l, cond, node->c.cond);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN &&
        ir_jnz(l->cur, cond, body_b, end_b) != 0) {
      fail_at(l, node, "cannot lower do condition");
      return;
    }
    l->cur = end_b;
    return;
  }
  case NODE_FOR: {
    IrBlock *cond_b = new_block(l), *body_b = new_block(l),
            *step_b = new_block(l), *end_b = new_block(l);
    if (!cond_b || !body_b || !step_b || !end_b) {
      fail_at(l, node, "out of memory while lowering for statement");
      return;
    }
    if (node->loop.init) {
      Node *init = node->loop.init;
      if (init->kind == NODE_OBJECT || init->kind == NODE_PROTOTYPE ||
          init->kind == NODE_FUNCTION)
        lower_decl_chain(l, init);
      else
        (void)lower_expr(l, init);
      if (l->failed)
        return;
    }
    emit_jmp(l, cond_b);
    l->cur = cond_b;
    if (node->loop.cond) {
      IrValue cond = lower_expr(l, node->loop.cond);
      if (l->failed)
        return;
      cond = to_bool(l, cond, node->loop.cond);
      if (l->failed)
        return;
      if (l->cur->term == IR_OPEN &&
          ir_jnz(l->cur, cond, body_b, end_b) != 0) {
        fail_at(l, node, "cannot lower for condition");
        return;
      }
    } else {
      emit_jmp(l, body_b);
    }
    l->breaks[l->break_depth++] = end_b;
    l->continues[l->continue_depth++] = step_b;
    l->cur = body_b;
    lower_stmt(l, node->loop.body);
    if (!l->failed && l->cur->term == IR_OPEN)
      emit_jmp(l, step_b);
    l->break_depth--;
    l->continue_depth--;
    if (l->failed)
      return;
    l->cur = step_b;
    if (node->loop.step) {
      (void)lower_expr(l, node->loop.step);
      if (l->failed)
        return;
    }
    emit_jmp(l, cond_b);
    l->cur = end_b;
    return;
  }
  case NODE_BREAK:
    if (l->break_depth == 0) {
      fail_at(l, node, "break outside a loop or switch in IR lowering");
      return;
    }
    emit_jmp(l, l->breaks[l->break_depth - 1]);
    return;
  case NODE_CONTINUE:
    if (l->continue_depth == 0) {
      fail_at(l, node, "continue outside a loop in IR lowering");
      return;
    }
    emit_jmp(l, l->continues[l->continue_depth - 1]);
    return;
  case NODE_LABEL: {
    IrBlock *b = label_block(l, node->label, node);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN && l->cur != b)
      ir_jmp(l->cur, b);
    l->cur = b;
    if (node->c.ifnode)
      lower_stmt(l, node->c.ifnode);
    return;
  }
  case NODE_GOTO: {
    IrBlock *b = label_block(l, node->label, node);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN)
      ir_jmp(l->cur, b);
    return;
  }
  case NODE_CASE:
  case NODE_DEFAULT: {
    SwitchCtx *ctx = l->switch_depth ? l->switches[l->switch_depth - 1] : NULL;
    CaseEnt *ent = ctx ? switch_find_case(ctx, node) : NULL;
    if (!ent) {
      fail_at(l, node, "case label has no lowered switch target");
      return;
    }
    if (l->cur->term == IR_OPEN && l->cur != ent->block)
      ir_jmp(l->cur, ent->block);
    l->cur = ent->block;
    if (node->c.ifnode)
      lower_stmt(l, node->c.ifnode);
    return;
  }
  case NODE_SWITCH:
    lower_switch(l, node);
    return;
  default:
    fail_at(l, node, "unsupported statement in IR lowering");
    return;
  }
}

static void lower_stmt_list(Lower *l, Node *node) {
  Node *n;
  for (n = node; n && !l->failed; n = n->next) {
    if (l->cur->term != IR_OPEN && n->kind != NODE_LABEL)
      continue; /* unreachable code after return/goto/break/continue */
    lower_stmt(l, n);
  }
}

static int lower_function(Lower *l, Node *node) {
  Type *ftype = node->symbol ? node->symbol->type : node->type;
  Type *rtype;
  IrType rir;
  Node *param;
  IrFunction *fn;
  IrBlock *entry;

  if (!ftype || !(ftype->kind & TYPE_FUNCTION)) {
    fail_at(l, node, "function has no function type in IR lowering");
    return -1;
  }
  rtype = ftype->ty_func.rtype;
  rir = ir_type_of(rtype);
  if (rir != IR_VOID && rir != IR_W && rir != IR_L && rir != IR_PTR) {
    fail_at(l, node, "unsupported return type in IR lowering");
    return -1;
  }
  const char *fname = node->decl.name ? node->decl.name->spelling : NULL;
  if (!fname) {
    fail_at(l, node, "function has no name in IR lowering");
    return -1;
  }
  fn = ir_function(l->module, fname, rir);
  if (!fn) {
    fail_at(l, node, "cannot create function in IR lowering");
    return -1;
  }
  l->fn = fn;
  l->return_type = rtype;
  l->cur = NULL;
  l->entry = NULL;
  l->slots = NULL;
  l->slot_count = l->slot_cap = 0;
  l->labels = NULL;
  l->label_count = l->label_cap = 0;
  l->break_depth = 0;
  l->continue_depth = 0;
  l->switch_depth = 0;

  for (param = node->decl.params; param; param = param->next) {
    IrType pt;
    IrValue pv;
    const char *pname;
    if (param->kind != NODE_OBJECT) {
      fail_at(l, param, "unsupported parameter in IR lowering");
      return -1;
    }
    pt = ir_type_of(param->type);
    pname = param->decl.name ? param->decl.name->spelling : NULL;
    if ((pt != IR_W && pt != IR_L && pt != IR_PTR) || !pname) {
      fail_at(l, param, "unsupported parameter type in IR lowering");
      return -1;
    }
    if (ir_param(fn, pname, pt, &pv) != 0) {
      fail_at(l, param, "cannot create parameter in IR lowering");
      return -1;
    }
  }

  entry = ir_block(fn, "entry");
  if (!entry) {
    fail_at(l, node, "cannot create entry block in IR lowering");
    return -1;
  }
  l->entry = entry;
  l->cur = entry;

  collect_locals(l, node->decl.body);
  if (l->failed)
    return -1;

  for (param = node->decl.params; param; param = param->next) {
    int id;
    IrValue addr, pv;
    Node *p = param;
    pv = ir_none();
    for (IrParam *ip = fn->params; ip; ip = ip->next) {
      const char *pn = p->decl.name ? p->decl.name->spelling : "";
      if (!strcmp(ip->name, pn)) {
        pv = ip->value;
        break;
      }
    }
    id = (param->symbol && param->symbol->id) ? param->symbol->id
                                              : param->binding_id;
    IrType it = ir_type_of(param->type);
    int size = param->type->size <= 4 ? 4 : 8;
    addr = ir_temp(fn, IR_PTR);
    if (ir_alloc(entry, addr, size) != 0 ||
        slot_add(l, id, addr) != 0 ||
        ir_store(entry, pv, addr) != 0) {
      fail_at(l, param, "cannot store parameter in IR lowering");
      return -1;
    }
  }

  if (node->decl.body) {
    if (node->decl.body->kind == NODE_BLOCK)
      lower_stmt_list(l, node->decl.body->c.ifnode);
    else
      lower_stmt(l, node->decl.body);
  }
  if (l->failed)
    return -1;

  if (l->cur->term == IR_OPEN) {
    if (rir == IR_VOID) {
      if (ir_ret(l->cur, ir_none()) != 0) {
        fail_at(l, node, "cannot terminate function in IR lowering");
        return -1;
      }
    } else {
      if (ir_ret(l->cur, ir_imm(rir, 0)) != 0) {
        fail_at(l, node, "cannot terminate function in IR lowering");
        return -1;
      }
    }
  }

  free(l->slots);
  l->slots = NULL;
  l->slot_count = l->slot_cap = 0;
  for (size_t k = 0; k < l->label_count; k++)
    free(l->labels[k].name);
  free(l->labels);
  l->labels = NULL;
  l->label_count = l->label_cap = 0;
  return 0;
}

typedef struct GlobalEnt {
  Symbol *symbol;
  Type *type;
  int has_init;
  int64_t init;
} GlobalEnt;

int lower_unit(Unit *unit, IrModule **out) {
  Lower l;
  Node *n;
  GlobalEnt *globals = NULL;
  size_t global_count = 0, global_cap = 0;

  if (out)
    *out = NULL;
  if (!unit || !unit->tree || !out)
    return -1;

  memset(&l, 0, sizeof l);
  l.unit = unit;
  l.module = ir_module_new();
  if (!l.module) {
    source_error(unit->source, 1, 1, "out of memory while lowering");
    return 1;
  }

  /* Collect file-scope objects before lowering functions so every
     identifier can refer to the data definition. */
  for (n = unit->tree->decl.body; n && !l.failed; n = n->next) {
    GlobalEnt *g = NULL;
    IrType gt;
    if (n->kind != NODE_OBJECT)
      continue;
    if (n->storage_class == 3)
      continue;
    if (!n->symbol || n->symbol->kind != SYMBOL_OBJECT || !n->symbol->ident ||
        !n->symbol->ident->spelling || !n->type) {
      fail_at(&l, n, "unsupported global declaration in IR lowering");
      break;
    }
    gt = ir_type_of(n->type);
    if (gt != IR_W && gt != IR_L && gt != IR_PTR) {
      fail_at(&l, n, "unsupported global variable type in IR lowering");
      break;
    }
    for (size_t k = 0; k < global_count; k++)
      if (globals[k].symbol == n->symbol) {
        g = &globals[k];
        break;
      }
    if (!g) {
      if (global_count == global_cap) {
        size_t cap = global_cap ? global_cap * 2 : 8;
        GlobalEnt *grown = (GlobalEnt *)realloc(globals,
          cap * sizeof *grown);
        if (!grown) {
          fail_at(&l, n, "out of memory while lowering");
          break;
        }
        globals = grown;
        global_cap = cap;
      }
      g = &globals[global_count++];
      g->symbol = n->symbol;
      g->type = n->type;
      g->has_init = 0;
      g->init = 0;
    }
    if (n->decl.init) {
      int64_t value = 0;
      if (eval_const_int(n->decl.init, &value) != 0) {
        fail_at(&l, n,
          "initializer for global variable is not a constant in IR lowering");
        break;
      }
      g->has_init = 1;
      g->init = value;
    }
  }
  for (size_t k = 0; k < global_count && !l.failed; k++) {
    IrType gt = ir_type_of(globals[k].type);
    int width = gt == IR_W ? 4 : 8;
    int64_t init = globals[k].has_init ? globals[k].init : 0;
    if (width == 4)
      init = (int32_t)init;
    if (ir_data_scalar(l.module, globals[k].symbol->ident->spelling,
          width, init) != 0) {
      fail_at(&l, NULL, "cannot define global variable in IR lowering");
      break;
    }
  }
  free(globals);

  for (n = unit->tree->decl.body; n && !l.failed; n = n->next) {
    switch (n->kind) {
    case NODE_FUNCTION:
      lower_function(&l, n);
      break;
    case NODE_PROTOTYPE:
    case NODE_OBJECT:
      break;
    default:
      fail_at(&l, n, "unsupported top-level declaration in IR lowering");
      break;
    }
  }
  if (l.failed) {
    ir_module_destroy(l.module);
    return 1;
  }
  *out = l.module;
  return 0;
}
