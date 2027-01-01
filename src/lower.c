#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/error.h"
#include "qcc/literal.h"
#include "qcc/lower.h"

typedef struct Slot {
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
  int has_sret;
  IrValue sret_addr;
  int stack_guard_active;
  IrValue stack_guard_slot;
  int failed;
  int next_block;
  int next_label;
  Slot *slots;
  size_t slot_count, slot_cap;
  /* binding id -> slots[] index + 1, zero when the id has no slot */
  int *slot_index;
  size_t slot_index_cap;
  IrBlock **breaks;
  int break_depth, break_cap;
  IrBlock **continues;
  int continue_depth, continue_cap;
  SwitchCtx **switches;
  int switch_depth, switch_cap;
  LabelTarget *labels;
  size_t label_count, label_cap;
  size_t anon_counter;
  size_t asm_counter;
} Lower;
static IrValue lower_atomic_load_at(Lower *l, IrValue addr, Type *type,
                                    Node *at);
static int lower_atomic_store_at(Lower *l, IrValue val, IrValue addr,
                                 Type *type, Node *at);
static IrValue lower_atomic_assign(Lower *l, Node *node, IrValue addr,
                                   Type *type);
static IrValue lower_atomic_incdec(Lower *l, Node *node, IrValue addr,
                                   Type *type, int is_dec, int postfix);
static IrValue lower_zero_ir(Lower *l, IrType type, const Node *where);
static IrValue lower_expr(Lower *l, Node *node);
static IrValue lower_value(Lower *l, Node *node);
static IrValue lower_truth(Lower *l, Node *node);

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
  return qcc_error_source(src, line, col, "%s", msg);
}

static IrType ir_type_of(const Type *t) {
  if (!t)
    return IR_INVALID;
  if (t->kind & TYPE_VOID)
    return IR_VOID;
  if (t->kind & TYPE_POINTER)
    return IR_PTR;
  if (t->kind & TYPE_FLOAT)
    return IR_S;
  if (t->kind & (TYPE_DOUBLE | TYPE_LDOUBLE))
    return IR_D;
  if (t->kind == TYPE_BOOL)
    return IR_W;
  if (TYPE_IS_INTEGER(t))
    return t->size <= 4 ? IR_W : IR_L;
  return IR_INVALID;
}

static int slot_find(Lower *l, int id, IrValue *out) {
  int index;

  if (id < 0 || (size_t)id >= l->slot_index_cap)
    return 0;
  index = l->slot_index[id];
  if (index == 0)
    return 0;
  if (out)
    *out = l->slots[index - 1].addr;
  return 1;
}

static int slot_add(Lower *l, int id, IrValue addr) {
  if (id < 0)
    return -1;
  if ((size_t)id >= l->slot_index_cap) {
    size_t need = (size_t)id + 1;
    size_t cap = l->slot_index_cap ? l->slot_index_cap : 16;
    int *indexes;

    while (cap < need) {
      if (cap > (size_t)INT_MAX / 2)
        return -1;
      cap *= 2;
    }
    indexes = (int *)realloc(l->slot_index, cap * sizeof *indexes);
    if (!indexes)
      return -1;
    memset(indexes + l->slot_index_cap, 0,
           (cap - l->slot_index_cap) * sizeof *indexes);
    l->slot_index = indexes;
    l->slot_index_cap = cap;
  }
  /* Keep the first slot for a binding, matching the old linear scan. */
  if (l->slot_index[id] != 0)
    return 0;
  if (l->slot_count >= (size_t)INT_MAX)
    return -1;
  if (l->slot_count == l->slot_cap) {
    size_t cap = l->slot_cap ? l->slot_cap * 2 : 16;
    Slot *grown = (Slot *)realloc(l->slots, cap * sizeof *grown);
    if (!grown)
      return -1;
    l->slots = grown;
    l->slot_cap = cap;
  }
  l->slots[l->slot_count] = (Slot){addr};
  l->slot_index[id] = (int)(l->slot_count + 1);
  l->slot_count++;
  return 0;
}

/* Single teardown owner for per-function lowering state. Safe on an
 * already-cleared Lower: every field is reset after its release. */
static void lower_state_clear(Lower *l) {
  free(l->slots);
  l->slots = NULL;
  l->slot_count = l->slot_cap = 0;
  free(l->slot_index);
  l->slot_index = NULL;
  l->slot_index_cap = 0;
  for (size_t k = 0; k < l->label_count; k++)
    free(l->labels[k].name);
  free(l->labels);
  l->labels = NULL;
  l->label_count = l->label_cap = 0;
  free(l->breaks);
  l->breaks = NULL;
  l->break_depth = l->break_cap = 0;
  free(l->continues);
  l->continues = NULL;
  l->continue_depth = l->continue_cap = 0;
  free(l->switches);
  l->switches = NULL;
  l->switch_depth = l->switch_cap = 0;
}

static int grow_capacity(int cap, int initial, size_t elem_size, int *next) {
  int grown;
  if (cap < 0 || elem_size == 0 || cap > INT_MAX / 2)
    return -1;
  grown = cap ? cap * 2 : initial;
  if ((size_t)grown > SIZE_MAX / elem_size)
    return -1;
  *next = grown;
  return 0;
}

static int push_break(Lower *l, IrBlock *block) {
  if (l->break_depth == l->break_cap) {
    int cap;
    IrBlock **grown;
    if (grow_capacity(l->break_cap, 128, sizeof *grown, &cap) != 0)
      return -1;
    grown = (IrBlock **)realloc(l->breaks, (size_t)cap * sizeof *grown);
    if (!grown)
      return -1;
    l->breaks = grown;
    l->break_cap = cap;
  }
  l->breaks[l->break_depth++] = block;
  return 0;
}

static int push_continue(Lower *l, IrBlock *block) {
  if (l->continue_depth == l->continue_cap) {
    int cap;
    IrBlock **grown;
    if (grow_capacity(l->continue_cap, 128, sizeof *grown, &cap) != 0)
      return -1;
    grown = (IrBlock **)realloc(l->continues, (size_t)cap * sizeof *grown);
    if (!grown)
      return -1;
    l->continues = grown;
    l->continue_cap = cap;
  }
  l->continues[l->continue_depth++] = block;
  return 0;
}

static int push_switch(Lower *l, SwitchCtx *ctx) {
  if (l->switch_depth == l->switch_cap) {
    int cap;
    SwitchCtx **grown;
    if (grow_capacity(l->switch_cap, 64, sizeof *grown, &cap) != 0)
      return -1;
    grown = (SwitchCtx **)realloc(l->switches, (size_t)cap * sizeof *grown);
    if (!grown)
      return -1;
    l->switches = grown;
    l->switch_cap = cap;
  }
  l->switches[l->switch_depth++] = ctx;
  return 0;
}

static int push_loop_targets(Lower *l, IrBlock *brk, IrBlock *cont) {
  if (push_break(l, brk) != 0)
    return -1;
  if (push_continue(l, cont) != 0) {
    l->break_depth--;
    return -1;
  }
  return 0;
}

static int push_switch_targets(Lower *l, SwitchCtx *ctx, IrBlock *brk) {
  if (push_switch(l, ctx) != 0)
    return -1;
  if (push_break(l, brk) != 0) {
    l->switch_depth--;
    return -1;
  }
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

static int type_is_unsigned(const Type *t) {
  if (!t)
    return 0;
  if (t->kind & (TYPE_POINTER | TYPE_ARRAY | TYPE_FUNCTION))
    return 1;
  if (t->kind == TYPE_BOOL)
    return 1;
  return type_isunsign(t) ? 1 : 0;
}

static IrValue float_bits_value(IrType type, double d) {
  if (type == IR_S) {
    float f = (float)d;
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return ir_imm(IR_S, (int64_t)u);
  } else {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return ir_imm(IR_D, (int64_t)u);
  }
}

static IrValue convert_value(Lower *l, IrValue v, const Type *target,
                             const Type *source, const Node *where) {
  IrType want = ir_type_of(target);
  if (want == IR_INVALID) {
    fail_at(l, where, "unsupported type in IR lowering");
    return ir_none();
  }
  if (want == IR_VOID)
    return ir_none();
  if (want == IR_W && target && target->kind == TYPE_BOOL) {
    IrValue dest;
    if (!v.temp && !v.global)
      return ir_imm(IR_W, v.imm != 0);
    if (v.type == IR_S || v.type == IR_D) {
      IrValue z = lower_zero_ir(l, v.type, where);
      if (l->failed)
        return ir_none();
      dest = ir_temp(l->fn, IR_W);
      if (ir_append(l->cur, IR_NE, dest, v, z) != 0) {
        fail_at(l, where, "cannot lower boolean conversion");
        return ir_none();
      }
      return dest;
    }
    if (v.type != IR_W && v.type != IR_L && v.type != IR_PTR) {
      fail_at(l, where, "unsupported boolean conversion");
      return ir_none();
    }
    dest = ir_temp(l->fn, IR_W);
    if (ir_append(l->cur, IR_NE, dest, v, ir_imm(v.type, 0)) != 0) {
      fail_at(l, where, "cannot lower boolean conversion");
      return ir_none();
    }
    return dest;
  }
  if (want == IR_W && target && TYPE_IS_INTEGER(target) && target->size > 0 &&
      target->size < 4) {
    int width = target->size;
    int is_unsigned = type_isunsign(target);
    if (v.type != IR_W) {
      if (v.type == IR_S || v.type == IR_D) {
        IrValue d = ir_temp(l->fn, IR_W);
        if (ir_f2i(l->cur, d, v, is_unsigned) != 0) {
          fail_at(l, where, "cannot convert floating value to narrow type");
          return ir_none();
        }
        v = d;
      } else if (!v.temp && !v.global) {
        v = ir_imm(IR_W, (int32_t)v.imm);
      } else if (v.type == IR_L || v.type == IR_PTR) {
        IrValue d = ir_temp(l->fn, IR_W);
        if (ir_trunc(l->cur, d, v) != 0) {
          fail_at(l, where, "cannot narrow value conversion");
          return ir_none();
        }
        v = d;
      } else {
        fail_at(l, where, "unsupported narrow conversion");
        return ir_none();
      }
    }
    if (!v.temp && !v.global) {
      int64_t imm = v.imm;
      if (width == 1)
        imm = is_unsigned ? (int64_t)(uint8_t)imm : (int64_t)(int8_t)imm;
      else
        imm = is_unsigned ? (int64_t)(uint16_t)imm : (int64_t)(int16_t)imm;
      return ir_imm(IR_W, imm);
    }
    if (is_unsigned) {
      IrValue dest = ir_temp(l->fn, IR_W);
      int64_t mask = width == 1 ? 255 : 65535;
      if (ir_append(l->cur, IR_AND, dest, v, ir_imm(IR_W, mask)) != 0) {
        fail_at(l, where, "cannot mask narrow conversion");
        return ir_none();
      }
      return dest;
    } else {
      int64_t shift = width == 1 ? 24 : 16;
      IrValue tmp = ir_temp(l->fn, IR_W);
      IrValue dest = ir_temp(l->fn, IR_W);
      if (ir_append(l->cur, IR_SHL, tmp, v, ir_imm(IR_W, shift)) != 0 ||
          ir_append(l->cur, IR_SAR, dest, tmp, ir_imm(IR_W, shift)) != 0) {
        fail_at(l, where, "cannot sign-extend narrow conversion");
        return ir_none();
      }
      return dest;
    }
  }
  if (v.type == want)
    return v;
  if (want == IR_S || want == IR_D) {
    if (v.type == IR_S || v.type == IR_D) {
      IrValue dest = ir_temp(l->fn, want);
      int status =
          want == IR_D ? ir_fext(l->cur, dest, v) : ir_ftrunc(l->cur, dest, v);
      if (status != 0) {
        fail_at(l, where, "cannot lower floating precision conversion");
        return ir_none();
      }
      return dest;
    }
    if (v.type == IR_W || v.type == IR_L) {
      if (!v.temp && !v.global) {
        double d;
        if (v.type == IR_W) {
          if (type_is_unsigned(source))
            d = (double)(uint32_t)v.imm;
          else
            d = (double)(int32_t)v.imm;
        } else {
          if (type_is_unsigned(source))
            d = (double)(uint64_t)v.imm;
          else
            d = (double)(int64_t)v.imm;
        }
        return float_bits_value(want, d);
      } else {
        IrValue dest = ir_temp(l->fn, want);
        if (ir_i2f(l->cur, dest, v, type_is_unsigned(source)) != 0) {
          fail_at(l, where, "cannot lower integer to floating conversion");
          return ir_none();
        }
        return dest;
      }
    }
    fail_at(l, where, "unsupported floating conversion in IR lowering");
    return ir_none();
  }
  if (v.type == IR_S || v.type == IR_D) {
    if (want == IR_W || want == IR_L) {
      IrValue dest = ir_temp(l->fn, want);
      if (ir_f2i(l->cur, dest, v, type_is_unsigned(target)) != 0) {
        fail_at(l, where, "cannot lower floating to integer conversion");
        return ir_none();
      }
      return dest;
    }
    fail_at(l, where, "unsupported floating conversion in IR lowering");
    return ir_none();
  }
  if (!v.temp && !v.global) {
    /* An immediate can be retagged and resized directly. */
    int64_t imm = v.imm;
    if (want == IR_W)
      imm = (int32_t)imm;
    else if ((want == IR_L || want == IR_PTR) && v.type == IR_W) {
      if (type_is_unsigned(source))
        imm = (int64_t)(uint32_t)imm;
      else
        imm = (int64_t)(int32_t)imm;
    }
    return ir_imm(want, imm);
  }
  if (v.type == IR_W && (want == IR_L || want == IR_PTR)) {
    IrValue dest = ir_temp(l->fn, want);
    if (ir_ext(l->cur, dest, v, type_is_unsigned(source)) != 0) {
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

static int lower_mem_type(Type *type, int *width, int *is_signed) {
  if (!type || !width || !is_signed)
    return -1;
  if (type->kind & TYPE_POINTER) {
    *width = 8;
    *is_signed = 0;
    return 0;
  }
  if (TYPE_IS_FLOATING(type)) {
    *width = type->size <= 4 ? 4 : 8;
    *is_signed = 0;
    return 0;
  }
  if (TYPE_IS_INTEGER(type) || (type->kind & TYPE_ENUM) ||
      type->kind == TYPE_BOOL) {
    int w = type->size;
    if (w != 1 && w != 2 && w != 4 && w != 8)
      w = (type->kind & TYPE_LONG) ? 8 : 4;
    *width = w;
    *is_signed = (type_isunsign(type) || type->kind == TYPE_BOOL) ? 0 : 1;
    return 0;
  }
  return -1;
}

static IrValue lower_load_typed(Lower *l, IrValue addr, Type *type,
                                const Node *at) {
  IrType it = ir_type_of(type);
  IrValue val;
  int width = 4, sgn = 1;
  if (it == IR_INVALID || lower_mem_type(type, &width, &sgn) != 0) {
    fail_at(l, at, "unsupported load type in IR lowering");
    return ir_none();
  }
  val = ir_temp(l->fn, it);
  if (ir_load_ext(l->cur, val, addr, width, sgn) != 0) {
    fail_at(l, at, "cannot lower typed load");
    return ir_none();
  }
  return val;
}

static int lower_store_typed(Lower *l, IrValue val, IrValue addr, Type *type,
                             const Node *at) {
  int width = 4, sgn = 1;
  if (lower_mem_type(type, &width, &sgn) != 0) {
    fail_at(l, at, "unsupported store type in IR lowering");
    return -1;
  }
  if (ir_store_width(l->cur, val, addr, width) != 0) {
    fail_at(l, at, "cannot lower typed store");
    return -1;
  }
  return 0;
}

static IrValue lower_zero_ir(Lower *l, IrType type, const Node *where) {
  IrValue addr = ir_temp(l->fn, IR_PTR);
  int size = type == IR_D ? 8 : 4;
  IrValue zero, val;
  if (ir_alloc(l->cur, addr, 16) != 0) {
    fail_at(l, where, "cannot materialize zero value");
    return ir_none();
  }
  (void)size;
  zero = ir_imm(IR_L, 0);
  if (ir_store_width(l->cur, zero, addr, 8) != 0) {
    fail_at(l, where, "cannot materialize zero value");
    return ir_none();
  }
  val = ir_temp(l->fn, type);
  if (ir_load_ext(l->cur, val, addr, type == IR_D ? 8 : 4, 0) != 0) {
    fail_at(l, where, "cannot load zero value");
    return ir_none();
  }
  return val;
}

static IrValue to_bool(Lower *l, IrValue v, const Node *where) {
  if (l->failed)
    return ir_none();
  if (v.type == IR_D || v.type == IR_S) {
    IrValue z = lower_zero_ir(l, v.type, where);
    IrValue dest = ir_temp(l->fn, IR_W);
    if (l->failed)
      return ir_none();
    if (ir_append(l->cur, IR_NE, dest, v, z) != 0) {
      fail_at(l, where, "cannot lower condition");
      return ir_none();
    }
    return dest;
  }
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

static IrValue lower_value(Lower *l, Node *node) {
  if (l->failed)
    return ir_none();
  if (!node || node->conv_kind != SEM_CONV_VALUE || !node->conv_type) {
    fail_at(l, node,
            "internal error: missing conversion annotation in IR lowering");
    return ir_none();
  }
  return lower_expr(l, node);
}

static IrValue lower_truth(Lower *l, Node *node) {
  if (l->failed)
    return ir_none();
  if (!node || node->conv_kind != SEM_CONV_TRUTH || !node->conv_type) {
    fail_at(l, node, "internal error: missing truth annotation in IR lowering");
    return ir_none();
  }
  return lower_expr(l, node);
}

static int eval_const_int(Node *node, int64_t *out) {
  return const_eval_int(node, NULL,
                        CONST_ALLOW_CASTS | CONST_ALLOW_COMMA | CONST_LC_SHORT |
                            CONST_TERNARY_SHORT | CONST_ALLOW_FLOAT,
                        out, NULL)
             ? 0
             : -1;
}

static IrValue lower_expr(Lower *l, Node *node);
static void lower_stmt(Lower *l, Node *node);
static IrValue lower_string(Lower *l, Node *node);
static IrValue lower_zero_ir(Lower *l, IrType type, const Node *where);
static IrValue lower_zero_ir(Lower *l, IrType type, const Node *where);
static size_t static_type_size(Type *type, Node *init);
static int emit_static_object_for(IrModule *m, const char *name, Type *type,
                                  Node *init);
static int is_aggregate_type(const Type *t);
static void lower_stmt_list(Lower *l, Node *node);

static int alloc_local_slot(Lower *l, Node *node, Type *type, int id) {
  IrType it = ir_type_of(type);
  int size;
  IrValue addr;

  if (type->kind & (TYPE_STRUCT | TYPE_UNION | TYPE_ARRAY)) {
    size_t bytes = static_type_size(
        type, node && node->kind == NODE_OBJECT ? node->decl.init : NULL);
    if (bytes == 0)
      bytes = 1;
    if (bytes > 65536) {
      fail_at(l, node, "local object is too large in IR lowering");
      return -1;
    }
    size = (int)((bytes + 15u) & ~15u);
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
  if (it != IR_W && it != IR_L && it != IR_PTR && it != IR_S && it != IR_D) {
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
      if (n->loop.init && (n->loop.init->kind == NODE_OBJECT ||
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
  IrValue lhs = lower_truth(l, node->e.lhs);
  IrBlock *rhs_b, *short_b, *merge_b, *rhs_pred, *short_pred;
  IrValue rhs, short_val, result;

  if (l->failed)
    return ir_none();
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
  rhs = lower_truth(l, node->e.rhs);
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
  if (!name)
    return IR_COPY;
  if (!strcmp(name, "add"))
    return IR_ADD;
  if (!strcmp(name, "sub"))
    return IR_SUB;
  if (!strcmp(name, "mul"))
    return IR_MUL;
  if (!strcmp(name, "div"))
    return IR_DIV;
  if (!strcmp(name, "mod"))
    return IR_REM;
  if (!strcmp(name, "udiv"))
    return IR_UDIV;
  if (!strcmp(name, "umod"))
    return IR_UREM;
  if (!strcmp(name, "and"))
    return IR_AND;
  if (!strcmp(name, "or"))
    return IR_OR;
  if (!strcmp(name, "xor"))
    return IR_XOR;
  if (!strcmp(name, "shl"))
    return IR_SHL;
  if (!strcmp(name, "shr"))
    return IR_SAR;
  if (!strcmp(name, "eq"))
    return IR_EQ;
  if (!strcmp(name, "ne"))
    return IR_NE;
  if (!strcmp(name, "lt"))
    return IR_LT;
  if (!strcmp(name, "le"))
    return IR_LE;
  if (!strcmp(name, "gt"))
    return IR_GT;
  if (!strcmp(name, "ge"))
    return IR_GE;
  return IR_COPY;
}

static int is_cmp_op(IrOp op) { return op >= IR_EQ && op <= IR_UGE; }
static int is_arith_op(IrOp op) { return op >= IR_ADD && op <= IR_SAR; }

static int pointer_like(const Type *type) {
  return type && (type->kind & (TYPE_POINTER | TYPE_ARRAY));
}

static int pointer_elem_size(const Type *type) {
  const Type *elem = NULL;
  if (!type)
    return 1;
  if (type->kind & TYPE_POINTER)
    elem = type->ty_ptr;
  else if (type->kind & TYPE_ARRAY)
    elem = type->ty_array.atype;
  return (elem && elem->size > 0) ? elem->size : 1;
}

static IrValue ptr_index(Lower *l, IrValue index, Type *ptr_type,
                         const Node *where) {
  IrValue off;
  IrType it;
  int size = pointer_elem_size(ptr_type);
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

  if (name && !strcmp(name, "comma")) {
    (void)lower_expr(l, node->e.lhs);
    if (l->failed)
      return ir_none();
    if (is_aggregate_type(node->type))
      return lower_expr(l, node->e.rhs);
    return lower_value(l, node->e.rhs);
  }

  lhs = lower_value(l, node->e.lhs);
  if (l->failed)
    return ir_none();
  rhs = lower_value(l, node->e.rhs);
  if (l->failed)
    return ir_none();

  {
    Type *lt = node->e.lhs->type;
    Type *rt = node->e.rhs->type;
    if (pointer_like(lt) && pointer_like(rt) && !strcmp(name, "sub")) {
      IrValue ll = ir_temp(l->fn, IR_L);
      IrValue rr = ir_temp(l->fn, IR_L);
      IrValue diff = ir_temp(l->fn, IR_L);
      int size = pointer_elem_size(lt);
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
    if (pointer_like(lt) && TYPE_IS_INTEGER(rt) &&
        (!strcmp(name, "add") || !strcmp(name, "sub"))) {
      IrValue off = ptr_index(l, rhs, lt, node->e.rhs);
      IrValue dest = ir_temp(l->fn, IR_PTR);
      if (l->failed)
        return ir_none();
      if (lhs.type != IR_PTR) {
        fail_at(l, node->e.lhs, "unsupported pointer operand in IR lowering");
        return ir_none();
      }
      if (ir_append(l->cur, !strcmp(name, "sub") ? IR_SUB : IR_ADD, dest, lhs,
                    off) != 0) {
        fail_at(l, node, "cannot lower pointer arithmetic");
        return ir_none();
      }
      return dest;
    }
    if (pointer_like(rt) && TYPE_IS_INTEGER(lt) && !strcmp(name, "add")) {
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
  common = node->op_type;
  if (!common) {
    fail_at(l, node, "internal error: missing binary operation type");
    return ir_none();
  }
  if (is_cmp_op(op)) {
    if (type_is_unsigned(common)) {
      if (op == IR_LT)
        op = IR_ULT;
      else if (op == IR_LE)
        op = IR_ULE;
      else if (op == IR_GT)
        op = IR_UGT;
      else if (op == IR_GE)
        op = IR_UGE;
    }
    rtype = IR_W;
  } else if (!strcmp(name, "shl") || !strcmp(name, "shr")) {
    if (!strcmp(name, "shr") && type_is_unsigned(common))
      op = IR_SHR;
    rtype = ir_type_of(common);
  } else {
    if (type_is_unsigned(common)) {
      if (op == IR_DIV)
        op = IR_UDIV;
      else if (op == IR_REM)
        op = IR_UREM;
    }
    rtype = ir_type_of(common);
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
static IrValue lower_lvalue_addr_ex(Lower *l, Node *node, Type **type_out,
                                    int *binding_out, Field **field_out);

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
    if (!f->name && f->type && (f->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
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

static int lower_convert_ir(Lower *l, IrValue v, IrType want, const Type *from,
                            Node *at, IrValue *out) {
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
    if (ir_ext(l->cur, d, v, type_is_unsigned(from)) != 0) {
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

static int is_aggregate_type(const Type *t) {
  return t && (t->kind & (TYPE_STRUCT | TYPE_UNION | TYPE_ARRAY));
}

static IrValue lower_add_imm(Lower *l, IrValue base, size_t offset, Node *at) {
  IrType bt = base.type;
  IrValue off, dest;
  if (offset == 0)
    return base;
  if (bt != IR_PTR && bt != IR_L) {
    fail_at(l, at, "unsupported aggregate base pointer in IR lowering");
    return ir_none();
  }
  off = ir_imm(bt, (int64_t)offset);
  dest = ir_temp(l->fn, bt);
  if (ir_append(l->cur, IR_ADD, dest, base, off) != 0) {
    fail_at(l, at, "cannot lower aggregate offset");
    return ir_none();
  }
  return dest;
}

static int lower_store_bitfield_init(Lower *l, IrValue addr, Field *field,
                                     Node *value, Node *at) {
  int width = field->bitfield.length;
  int boff = field->bitfield.offset;
  int size = field->type && field->type->size > 0 ? field->type->size : 4;
  int base_bits = size * 8;
  IrType it = size == 8 ? IR_L : IR_W;
  unsigned long long type_mask =
      size == 8 ? ~0ULL
                : ((size == 4) ? 0xffffffffULL : ((1ULL << base_bits) - 1ULL));
  unsigned long long field_mask, clear_mask;
  IrValue v, raw, masked, placed, cleared, out;
  if ((size != 1 && size != 2 && size != 4 && size != 8) || width <= 0 ||
      width > 64 || boff < 0 || boff + width > base_bits)
    return -1;
  v = lower_value(l, value);
  if (l->failed)
    return -1;
  if (v.type != it) {
    IrValue conv;
    if (lower_convert_ir(l, v, it, field->type, at, &conv) != 0)
      return -1;
    v = conv;
  }
  field_mask =
      width == 64 ? ~0ULL
                  : (width >= base_bits ? type_mask : ((1ULL << width) - 1ULL));
  clear_mask = ~(field_mask << boff) & type_mask;
  raw = ir_temp(l->fn, it);
  if (ir_load_ext(l->cur, raw, addr, size, 0) != 0) {
    fail_at(l, at, "cannot load bit-field storage");
    return -1;
  }
  masked = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_AND, masked, v, ir_imm(it, (int64_t)field_mask)) !=
      0) {
    fail_at(l, at, "cannot mask bit-field value");
    return -1;
  }
  if (boff) {
    placed = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_SHL, placed, masked, ir_imm(it, boff)) != 0) {
      fail_at(l, at, "cannot place bit-field value");
      return -1;
    }
  } else {
    placed = masked;
  }
  cleared = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_AND, cleared, raw,
                ir_imm(it, (int64_t)clear_mask)) != 0) {
    fail_at(l, at, "cannot clear bit-field storage");
    return -1;
  }
  out = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_OR, out, cleared, placed) != 0) {
    fail_at(l, at, "cannot merge bit-field storage");
    return -1;
  }
  if (ir_store_width(l->cur, out, addr, size) != 0) {
    fail_at(l, at, "cannot store bit-field storage");
    return -1;
  }
  return 0;
}

static IrValue lower_load_bitfield(Lower *l, IrValue addr, const Field *field,
                                   const Node *at) {
  int width = field ? field->bitfield.length : 0;
  int boff = field ? field->bitfield.offset : 0;
  int size =
      (field && field->type && field->type->size > 0) ? field->type->size : 4;
  int base_bits = size * 8;
  IrType it = size == 8 ? IR_L : IR_W;
  unsigned long long field_mask;
  IrValue raw, shifted, masked, res;
  if (!l || !field || !field->type ||
      (size != 1 && size != 2 && size != 4 && size != 8) || width <= 0 ||
      width > base_bits || boff < 0 || boff + width > base_bits) {
    fail_at(l, at, "invalid bit-field access");
    return ir_none();
  }
  raw = ir_temp(l->fn, it);
  if (ir_load_ext(l->cur, raw, addr, size, 0) != 0) {
    fail_at(l, at, "cannot load bit-field storage");
    return ir_none();
  }
  shifted = raw;
  if (boff) {
    shifted = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_SHR, shifted, raw, ir_imm(it, boff)) != 0) {
      fail_at(l, at, "cannot shift bit-field storage");
      return ir_none();
    }
  }
  field_mask = width == 64 || width >= base_bits
                   ? (size == 8 ? ~0ULL
                                : (size == 4 ? 0xffffffffULL
                                             : ((1ULL << base_bits) - 1ULL)))
                   : ((1ULL << width) - 1ULL);
  masked = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_AND, masked, shifted,
                ir_imm(it, (int64_t)field_mask)) != 0) {
    fail_at(l, at, "cannot mask bit-field value");
    return ir_none();
  }
  res = masked;
  if (!type_isunsign(field->type) && field->type->kind != TYPE_BOOL &&
      width < base_bits) {
    IrValue shl = ir_temp(l->fn, it);
    IrValue sar = ir_temp(l->fn, it);
    int left = base_bits - width;
    if (ir_append(l->cur, IR_SHL, shl, masked, ir_imm(it, left)) != 0 ||
        ir_append(l->cur, IR_SAR, sar, shl, ir_imm(it, left)) != 0) {
      fail_at(l, at, "cannot sign-extend bit-field value");
      return ir_none();
    }
    res = sar;
  }
  return res;
}

static int lower_store_bitfield(Lower *l, IrValue addr, const Field *field,
                                IrValue val, Node *at) {
  int width = field ? field->bitfield.length : 0;
  int boff = field ? field->bitfield.offset : 0;
  int size =
      (field && field->type && field->type->size > 0) ? field->type->size : 4;
  int base_bits = size * 8;
  IrType it = size == 8 ? IR_L : IR_W;
  unsigned long long type_mask, field_mask, clear_mask;
  IrValue v, raw, masked, placed, cleared, out;
  if (!l || !field || !field->type ||
      (size != 1 && size != 2 && size != 4 && size != 8) || width <= 0 ||
      width > base_bits || boff < 0 || boff + width > base_bits) {
    fail_at(l, at, "invalid bit-field store");
    return -1;
  }
  v = val;
  if (v.type != it) {
    IrValue conv;
    if (lower_convert_ir(l, v, it, field->type, at, &conv) != 0)
      return -1;
    v = conv;
  }
  type_mask = size == 8
                  ? ~0ULL
                  : (size == 4 ? 0xffffffffULL : ((1ULL << base_bits) - 1ULL));
  field_mask =
      width == 64 || width >= base_bits ? type_mask : ((1ULL << width) - 1ULL);
  clear_mask = ~(field_mask << boff) & type_mask;
  raw = ir_temp(l->fn, it);
  if (ir_load_ext(l->cur, raw, addr, size, 0) != 0) {
    fail_at(l, at, "cannot load bit-field storage");
    return -1;
  }
  masked = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_AND, masked, v, ir_imm(it, (int64_t)field_mask)) !=
      0) {
    fail_at(l, at, "cannot mask bit-field value");
    return -1;
  }
  placed = masked;
  if (boff) {
    placed = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_SHL, placed, masked, ir_imm(it, boff)) != 0) {
      fail_at(l, at, "cannot place bit-field value");
      return -1;
    }
  }
  cleared = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_AND, cleared, raw,
                ir_imm(it, (int64_t)clear_mask)) != 0) {
    fail_at(l, at, "cannot clear bit-field storage");
    return -1;
  }
  out = ir_temp(l->fn, it);
  if (ir_append(l->cur, IR_OR, out, cleared, placed) != 0) {
    fail_at(l, at, "cannot merge bit-field storage");
    return -1;
  }
  if (ir_store_width(l->cur, out, addr, size) != 0) {
    fail_at(l, at, "cannot store bit-field storage");
    return -1;
  }
  return 0;
}

static IrValue lower_load_lvalue(Lower *l, IrValue addr, Type *type,
                                 Field *field, const Node *at) {
  if (field && field->bitfield.length > 0)
    return lower_load_bitfield(l, addr, field, at);
  return lower_load_typed(l, addr, type, at);
}

static int lower_store_lvalue(Lower *l, IrValue val, IrValue addr, Type *type,
                              Field *field, Node *at, IrValue *result) {
  if (field && field->bitfield.length > 0) {
    if (lower_store_bitfield(l, addr, field, val, at) != 0)
      return -1;
    if (result)
      *result = lower_load_bitfield(l, addr, field, at);
    return l->failed ? -1 : 0;
  }
  if (result)
    *result = val;
  return lower_store_typed(l, val, addr, type, at);
}

static IrValue lower_alloc_temp(Lower *l, size_t bytes, Node *at) {
  IrValue temp;
  int alloc;
  if (bytes == 0)
    bytes = 1;
  if (bytes > 65536) {
    fail_at(l, at, "temporary object is too large in IR lowering");
    return ir_none();
  }
  alloc = (int)((bytes + 15u) & ~15u);
  temp = ir_temp(l->fn, IR_PTR);
  if (ir_alloc(l->cur, temp, alloc) != 0) {
    fail_at(l, at, "cannot allocate temporary in IR lowering");
    return ir_none();
  }
  return temp;
}

static int lower_call_external(Lower *l, const char *name, size_t nargs,
                               IrValue *args, IrType result_type, Node *at) {
  IrValue result = ir_none();
  if (result_type != IR_VOID) {
    result = ir_temp(l->fn, result_type);
  }
  if (ir_call(l->cur, result, name, nargs, args) != 0) {
    fail_at(l, at, "cannot lower runtime helper call");
    return -1;
  }
  return 0;
}

static int lower_memcpy(Lower *l, IrValue dst, IrValue src, size_t bytes,
                        Node *at) {
  IrValue args[3];
  if (bytes == 0)
    return 0;
  args[0] = dst;
  args[1] = src;
  args[2] = ir_imm(IR_L, (int64_t)bytes);
  return lower_call_external(l, "memcpy", 3, args, IR_PTR, at);
}

static int lower_memzero(Lower *l, IrValue dst, size_t bytes, Node *at) {
  IrValue args[3];
  if (bytes == 0)
    return 0;
  args[0] = dst;
  args[1] = ir_imm(IR_W, 0);
  args[2] = ir_imm(IR_L, (int64_t)bytes);
  return lower_call_external(l, "memset", 3, args, IR_PTR, at);
}

static int lower_stack_guard_entry(Lower *l, IrBlock *entry, Node *at) {
  IrValue slot, args[1];
  if (!l->stack_guard_active)
    return 0;
  slot = ir_temp(l->fn, IR_PTR);
  if (ir_alloc(entry, slot, 16) != 0) {
    fail_at(l, at, "cannot allocate stack canary slot");
    return -1;
  }
  /* Pass the slot address to the helper so the slot escapes and the canary
   * stays in stack memory instead of being forwarded into a register. */
  args[0] = slot;
  if (ir_call(entry, ir_none(), "__qcc_stack_chk_guard_init", 1, args) != 0) {
    fail_at(l, at, "cannot initialize stack canary");
    return -1;
  }
  l->stack_guard_slot = slot;
  return 0;
}

static int lower_stack_guard_check(Lower *l, Node *at) {
  IrBlock *fail, *ok;
  IrValue saved, live, cmp;
  IrType rir;
  if (!l->stack_guard_active)
    return 0;
  fail = new_block(l);
  ok = new_block(l);
  if (!fail || !ok) {
    fail_at(l, at, "out of memory while lowering stack canary check");
    return -1;
  }
  saved = ir_temp(l->fn, IR_L);
  if (ir_load_ext(l->cur, saved, l->stack_guard_slot, 8, 0) != 0) {
    fail_at(l, at, "cannot load saved stack canary");
    return -1;
  }
  live = ir_temp(l->fn, IR_L);
  if (ir_call(l->cur, live, "__qcc_stack_chk_guard", 0, NULL) != 0) {
    fail_at(l, at, "cannot load stack canary");
    return -1;
  }
  cmp = ir_temp(l->fn, IR_W);
  if (ir_append(l->cur, IR_NE, cmp, saved, live) != 0 ||
      ir_jnz(l->cur, cmp, fail, ok) != 0) {
    fail_at(l, at, "cannot emit stack canary check");
    return -1;
  }
  l->cur = fail;
  if (ir_call(l->cur, ir_none(), "__stack_chk_fail", 0, NULL) != 0) {
    fail_at(l, at, "cannot call stack canary failure handler");
    return -1;
  }
  rir = is_aggregate_type(l->return_type) ? IR_VOID : ir_type_of(l->return_type);
  if (ir_ret(l->cur, rir == IR_VOID ? ir_none() : ir_imm(rir, 0)) != 0) {
    fail_at(l, at, "cannot terminate stack canary failure block");
    return -1;
  }
  l->cur = ok;
  return 0;
}

static int lower_init_into(Lower *l, IrValue base, Type *type, Node *init,
                           Node *at);
static int lower_init_designator(Lower *l, IrValue base, Type *type,
                                 Node *value, Node *des, Node *at);

static int field_is_unnamed_bitfield(const Field *f) {
  return f && !f->name && f->type &&
         !(f->type->kind & (TYPE_STRUCT | TYPE_UNION));
}

static Field *first_initializable_field(Field *f) {
  while (field_is_unnamed_bitfield(f))
    f = f->next;
  return f;
}

static int lower_init_value(Lower *l, IrValue base, Type *type, Node *value,
                            Node *at) {
  if (!type || l->failed)
    return -1;
  if (!value)
    return 0;
  if (value->kind == NODE_INITIALIZER && value->type == NULL)
    return lower_init_into(l, base, type, value, at);
  if (is_aggregate_type(type)) {
    Type *vt = value->type;
    if (value->kind == NODE_INITIALIZER && vt == NULL)
      return lower_init_into(l, base, type, value, at);
    if (type->kind & TYPE_ARRAY && value->kind == NODE_STRING)
      return lower_init_into(l, base, type, value, at);
    if (vt && (vt->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION))) {
      IrValue src = lower_expr(l, value);
      size_t sz = static_type_size(type, NULL);
      if (l->failed)
        return -1;
      return lower_memcpy(l, base, src, sz, at);
    }
    /* Brace elision: a scalar initializer for an aggregate starts at the
       first scalar subobject.  The caller has already zeroed the whole
       aggregate before descending into its elements. */
    if (type->kind & TYPE_ARRAY)
      return lower_init_value(l, base, type->ty_array.atype, value, at);
    if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
      Field *first = first_initializable_field(type->ty_comp.fields);
      IrValue faddr;
      if (!first)
        return 0;
      faddr = lower_add_imm(l, base, (size_t)first->offset, at);
      if (l->failed)
        return -1;
      if (first->bitfield.length > 0)
        return lower_store_bitfield_init(l, faddr, first, value, at);
      return lower_init_value(l, faddr, first->type, value, at);
    }
  }
  while (value && value->kind == NODE_INITIALIZER && value->type == NULL) {
    Node *elt = value->init.elements;
    while (elt && !elt->init.value)
      elt = elt->next;
    if (!elt)
      return 0;
    value = elt->init.value;
  }
  {
    IrValue v;
    v = lower_value(l, value);
    if (l->failed)
      return -1;
    if (lower_store_typed(l, v, base, type, at) != 0)
      return -1;
  }
  return 0;
}

static int lower_init_designator(Lower *l, IrValue base, Type *type,
                                 Node *value, Node *des, Node *at) {
  if (!des)
    return lower_init_value(l, base, type, value, at);
  if (des->kind == NODE_ACCESS) {
    int foff = 0;
    Field *field;
    IrValue addr;
    if (!type || !(type->kind & (TYPE_STRUCT | TYPE_UNION)))
      return -1;
    field = lower_find_field(type, des->access.member, &foff);
    if (!field) {
      fail_at(l, at, "initializer designator names an unknown member");
      return -1;
    }
    addr = lower_add_imm(l, base, (size_t)foff, at);
    if (l->failed)
      return -1;
    if (field->bitfield.length > 0) {
      if (des->next)
        return -1;
      return lower_store_bitfield_init(l, addr, field, value, at);
    }
    return lower_init_designator(l, addr, field->type, value, des->next, at);
  }
  if (des->kind == NODE_SUBSCRIPT) {
    int64_t iv = 0;
    Type *elem;
    size_t es, off;
    IrValue addr;
    if (!type || !(type->kind & TYPE_ARRAY))
      return -1;
    if (eval_const_int(des->e.lhs, &iv) != 0 || iv < 0) {
      fail_at(l, at, "initializer array index is not constant");
      return -1;
    }
    elem = type->ty_array.atype;
    es = static_type_size(elem, NULL);
    if (es == 0 && elem)
      es = (size_t)(elem->size > 0 ? elem->size : 1);
    off = (size_t)iv * es;
    addr = lower_add_imm(l, base, off, at);
    if (l->failed)
      return -1;
    return lower_init_designator(l, addr, elem, value, des->next, at);
  }
  return -1;
}

static int lower_init_into(Lower *l, IrValue base, Type *type, Node *init,
                           Node *at) {
  if (!type || l->failed)
    return -1;
  if (!init)
    return 0;
  if (is_aggregate_type(type)) {
    size_t total;
    if (init->kind != NODE_INITIALIZER &&
        !((type->kind & TYPE_ARRAY) && init->kind == NODE_STRING))
      return lower_init_value(l, base, type, init, at);
    total = static_type_size(type, init);
    if (lower_memzero(l, base, total, at) != 0)
      return -1;
  }
  if (type->kind & TYPE_ARRAY) {
    Type *elem = type->ty_array.atype;
    if (init->kind == NODE_STRING && elem && elem->size == 1 &&
        TYPE_IS_INTEGER(elem)) {
      DecodedString decoded;
      size_t len;
      size_t total = static_type_size(type, init);
      size_t copy;
      IrValue src;
      if (literal_decode_string(init->v.value ? init->v.value->spelling : NULL,
                                &decoded) != LITERAL_OK ||
          decoded.wide) {
        literal_decoded_string_free(&decoded);
        fail_at(l, at, "invalid string initializer in IR lowering");
        return -1;
      }
      len = decoded.units;
      literal_decoded_string_free(&decoded);
      copy = len + 1;
      if (copy > total)
        copy = total;
      src = lower_string(l, init);
      if (l->failed)
        return -1;
      return lower_memcpy(l, base, src, copy, at);
    }
    if (init->kind == NODE_STRING && elem && elem->size == 4 &&
        TYPE_IS_INTEGER(elem) && init->v.value && init->v.value->spelling &&
        init->v.value->spelling[0] == 'L') {
      DecodedString decoded;
      size_t len;
      size_t total = static_type_size(type, init);
      size_t copy;
      IrValue src;
      if (literal_decode_string(init->v.value ? init->v.value->spelling : NULL,
                                &decoded) != LITERAL_OK ||
          !decoded.wide) {
        literal_decoded_string_free(&decoded);
        fail_at(l, at, "invalid wide string initializer in IR lowering");
        return -1;
      }
      len = decoded.units;
      literal_decoded_string_free(&decoded);
      copy = (len + 1) * 4;
      if (copy > total)
        copy = total;
      src = lower_string(l, init);
      if (l->failed)
        return -1;
      return lower_memcpy(l, base, src, copy, at);
    }
    if (init->kind != NODE_INITIALIZER)
      return -1;
    {
      Node *elt;
      int cursor = 0;
      size_t es = static_type_size(elem, NULL);
      if (es == 0 && elem)
        es = (size_t)(elem->size > 0 ? elem->size : 1);
      for (elt = init->init.elements; elt && !l->failed; elt = elt->next) {
        int idx = cursor;
        Node *des = elt->init.designators;
        Node *rest = NULL;
        IrValue eaddr;
        if (des && des->kind == NODE_SUBSCRIPT) {
          int64_t iv = 0;
          if (eval_const_int(des->e.lhs, &iv) != 0 || iv < 0) {
            fail_at(l, at, "array initializer index is not constant");
            return -1;
          }
          idx = (int)iv;
          rest = des->next;
        }
        eaddr = lower_add_imm(l, base, (size_t)idx * es, at);
        if (l->failed)
          return -1;
        if (rest) {
          if (lower_init_designator(l, eaddr, elem, elt->init.value, rest,
                                    at) != 0)
            return -1;
        } else {
          if (lower_init_value(l, eaddr, elem, elt->init.value, at) != 0)
            return -1;
        }
        cursor = idx + 1;
      }
    }
    return 0;
  }
  if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
    if (init->kind != NODE_INITIALIZER)
      return -1;
    {
      Node *elt;
      Field *cursor = first_initializable_field(type->ty_comp.fields);
      for (elt = init->init.elements; elt && !l->failed; elt = elt->next) {
        Node *des = elt->init.designators;
        Node *value = elt->init.value;
        if (des) {
          if (lower_init_designator(l, base, type, value, des, at) != 0)
            return -1;
        } else {
          Field *f;
          IrValue faddr;
          if (!cursor) {
            fail_at(l, at, "too many struct initializer elements");
            return -1;
          }
          f = cursor;
          cursor = (type->kind & TYPE_UNION)
                       ? NULL
                       : first_initializable_field(f->next);
          faddr = lower_add_imm(l, base, (size_t)f->offset, at);
          if (l->failed)
            return -1;
          if (f->bitfield.length > 0) {
            if (lower_store_bitfield_init(l, faddr, f, value, at) != 0)
              return -1;
          } else if (lower_init_value(l, faddr, f->type, value, at) != 0) {
            return -1;
          }
        }
      }
    }
    return 0;
  }
  return lower_init_value(l, base, type, init, at);
}

static IrValue lower_access_addr(Lower *l, Node *node, Field **field_out) {
  int arrow = node->access.op && node->access.op->spelling &&
              strcmp(node->access.op->spelling, "->") == 0;
  Type *comp = NULL;
  IrValue base;
  Field *field;
  if (field_out)
    *field_out = NULL;
  if (arrow) {
    Type *ot = node->access.object ? node->access.object->type : NULL;
    base = lower_expr(l, node->access.object);
    if (l->failed)
      return ir_none();
    if (ot && (ot->kind & TYPE_ARRAY))
      comp = ot->ty_array.atype;
    else if (ot && (ot->kind & TYPE_POINTER) && ot->ty_ptr)
      comp = ot->ty_ptr;
    else {
      fail_at(l, node, "member access '->' requires pointer to struct");
      return ir_none();
    }
  } else {
    Type *ot = NULL;
    Node *obj = node->access.object;
    int lvalue_obj =
        obj && (obj->kind == NODE_IDENT || obj->kind == NODE_ACCESS ||
                obj->kind == NODE_SUBSCRIPT ||
                (obj->kind == NODE_INITIALIZER && obj->type) ||
                (obj->kind == NODE_UNARY && obj->sem_op &&
                 strcmp(obj->sem_op, "deref") == 0));
    if (lvalue_obj)
      base = lower_lvalue_addr(l, obj, &ot, NULL);
    else {
      base = lower_expr(l, obj);
      ot = obj ? obj->type : NULL;
    }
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
    if (field_out)
      *field_out = field;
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
  idx = lower_value(l, node->e.rhs);
  if (l->failed)
    return ir_none();
  pt = base.type;
  if (pt != IR_PTR && pt != IR_L && pt != IR_W) {
    fail_at(l, node, "unsupported subscript base type in IR lowering");
    return ir_none();
  }
  if (lower_convert_ir(l, idx, pt, node->e.rhs->conv_type, node, &cidx) != 0)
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

static IrValue lower_global_addr(const char *name, const Symbol *sym,
                                 IrType type) {
  if (sym && sym->is_thread_local)
    return ir_global_tls(name, type);
  return ir_global(name, type);
}

static IrValue lower_lvalue_addr_ex(Lower *l, Node *node, Type **type_out,
                                    int *binding_out, Field **field_out) {
  if (field_out)
    *field_out = NULL;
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
  if (node && node->kind == NODE_INITIALIZER && node->type) {
    IrValue addr = lower_expr(l, node);
    if (l->failed)
      return ir_none();
    if (type_out)
      *type_out = node->type;
    if (binding_out)
      *binding_out = 0;
    return addr;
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
    IrValue addr = lower_access_addr(l, node, field_out);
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
  if (node->symbol->linkage != SYMBOL_LINKAGE_NONE && node->symbol->ident &&
      node->symbol->ident->spelling) {
    addr =
        lower_global_addr(node->symbol->ident->spelling, node->symbol, IR_PTR);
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
      addr = lower_global_addr(owned, node->symbol, IR_PTR);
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

static IrValue lower_lvalue_addr(Lower *l, Node *node, Type **type_out,
                                 int *binding_out) {
  return lower_lvalue_addr_ex(l, node, type_out, binding_out, NULL);
}

static IrValue lower_assignment(Lower *l, Node *node) {
  const char *op = node->sem_op;
  Type *lhs_type;
  Field *lhs_field = NULL;
  IrValue addr, rhs, old, result;
  IrOp bop = IR_COPY;

  addr = lower_lvalue_addr_ex(l, node->e.lhs, &lhs_type, NULL, &lhs_field);
  if (l->failed)
    return ir_none();
  if (lhs_type && type_isatomic(lhs_type))
    return lower_atomic_assign(l, node, addr, lhs_type);

  if (!strcmp(op, "assign")) {
    IrValue stored;
    if (is_aggregate_type(lhs_type)) {
      rhs = lower_expr(l, node->e.rhs);
      if (l->failed)
        return ir_none();
      if (lower_memcpy(l, addr, rhs, static_type_size(lhs_type, NULL), node) !=
          0)
        return ir_none();
      return addr;
    }
    rhs = lower_value(l, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (lower_store_lvalue(l, rhs, addr, lhs_type, lhs_field, node, &stored) !=
        0)
      return ir_none();
    return stored;
  }

  if (!strcmp(op, "inc") || !strcmp(op, "dec")) {
    Type *op_type = node->op_type;
    if (!op_type) {
      fail_at(l, node, "internal error: missing increment operation type");
      return ir_none();
    }
    old = lower_load_lvalue(l, addr, lhs_type, lhs_field, node);
    if (l->failed)
      return ir_none();
    bop = !strcmp(op, "inc") ? IR_ADD : IR_SUB;
    if (lhs_type && (lhs_type->kind & TYPE_POINTER)) {
      IrType it = ir_type_of(lhs_type);
      long delta = (lhs_type->ty_ptr && lhs_type->ty_ptr->size > 0)
                       ? lhs_type->ty_ptr->size
                       : 1;
      result = ir_temp(l->fn, it);
      if (ir_append(l->cur, bop, result, old, ir_imm(it, delta)) != 0) {
        fail_at(l, node, "cannot lower increment");
        return ir_none();
      }
    } else {
      IrType ot = ir_type_of(op_type);
      IrType lt = ir_type_of(lhs_type);
      IrValue old_c = convert_value(l, old, op_type, lhs_type, node);
      IrValue neu_c, converted;
      if (l->failed)
        return ir_none();
      neu_c = ir_temp(l->fn, ot);
      if (ir_append(l->cur, bop, neu_c, old_c,
                    (ot == IR_S || ot == IR_D) ? float_bits_value(ot, 1.0)
                                               : ir_imm(ot, 1)) != 0) {
        fail_at(l, node, "cannot lower increment");
        return ir_none();
      }
      converted = convert_value(l, neu_c, lhs_type, op_type, node);
      if (l->failed)
        return ir_none();
      result = converted;
      (void)lt;
    }
    {
      IrValue stored;
      if (lower_store_lvalue(l, result, addr, lhs_type, lhs_field, node,
                             &stored) != 0)
        return ir_none();
      return stored;
    }
  }

  if (op && !strcmp(op, "add_assign"))
    bop = IR_ADD;
  else if (op && !strcmp(op, "sub_assign"))
    bop = IR_SUB;
  else if (op && !strcmp(op, "mul_assign"))
    bop = IR_MUL;
  else if (op && !strcmp(op, "div_assign"))
    bop = IR_DIV;
  else if (op && !strcmp(op, "mod_assign"))
    bop = IR_REM;
  else if (op && !strcmp(op, "shl_assign"))
    bop = IR_SHL;
  else if (op && !strcmp(op, "shr_assign"))
    bop = IR_SAR;
  else if (op && !strcmp(op, "and_assign"))
    bop = IR_AND;
  else if (op && !strcmp(op, "or_assign"))
    bop = IR_OR;
  else if (op && !strcmp(op, "xor_assign"))
    bop = IR_XOR;
  else {
    fail_at(l, node, "unsupported assignment operator in IR lowering");
    return ir_none();
  }
  if (!node->op_type) {
    fail_at(l, node,
            "internal error: missing compound assignment operation type");
    return ir_none();
  }
  old = lower_load_lvalue(l, addr, lhs_type, lhs_field, node);
  if (l->failed)
    return ir_none();
  rhs = lower_value(l, node->e.rhs);
  if (l->failed)
    return ir_none();
  if (lhs_type && (lhs_type->kind & TYPE_POINTER) &&
      (bop == IR_ADD || bop == IR_SUB)) {
    IrType pt = ir_type_of(lhs_type);
    int scale = (lhs_type->ty_ptr && lhs_type->ty_ptr->size > 0)
                    ? lhs_type->ty_ptr->size
                    : 1;
    IrValue lv = rhs, scaled = rhs, converted;
    if (lv.type != IR_L) {
      if (lower_convert_ir(l, lv, IR_L, pred_long, node, &lv) != 0)
        return ir_none();
    }
    if (scale != 1) {
      scaled = ir_temp(l->fn, IR_L);
      if (ir_append(l->cur, IR_MUL, scaled, lv, ir_imm(IR_L, scale)) != 0) {
        fail_at(l, node, "cannot lower pointer compound assignment");
        return ir_none();
      }
    }
    if (lower_convert_ir(l, scaled, pt, pred_long, node, &converted) != 0)
      return ir_none();
    result = ir_temp(l->fn, pt);
    if (ir_append(l->cur, bop, result, old, converted) != 0) {
      fail_at(l, node, "cannot lower compound assignment");
      return ir_none();
    }
    if (lower_store_lvalue(l, result, addr, lhs_type, lhs_field, node,
                           &result) != 0)
      return ir_none();
    return result;
  } else {
    Type *common = node->op_type;
    IrValue old_c = convert_value(l, old, common, lhs_type, node);
    IrValue result_c;
    if (l->failed)
      return ir_none();
    if (type_is_unsigned(common)) {
      if (bop == IR_DIV)
        bop = IR_UDIV;
      else if (bop == IR_REM)
        bop = IR_UREM;
      else if (bop == IR_SAR)
        bop = IR_SHR;
    }
    result_c = ir_temp(l->fn, ir_type_of(common));
    if (ir_append(l->cur, bop, result_c, old_c, rhs) != 0) {
      fail_at(l, node, "cannot lower compound assignment");
      return ir_none();
    }
    result = convert_value(l, result_c, lhs_type, common, node);
    if (l->failed)
      return ir_none();
  }
  {
    IrValue stored;
    if (lower_store_lvalue(l, result, addr, lhs_type, lhs_field, node,
                           &stored) != 0)
      return ir_none();
    return stored;
  }
}

static IrValue lower_unary(Lower *l, Node *node) {
  const char *op = node->sem_op;
  IrValue v, res;
  IrType it;

  if (op && !strcmp(op, "addr")) {
    Type *lt = NULL;
    if (node->e.lhs && node->e.lhs->kind == NODE_IDENT && node->e.lhs->symbol &&
        node->e.lhs->symbol->kind == SYMBOL_FUNCTION)
      return ir_global(node->e.lhs->symbol->ident->spelling, IR_PTR);
    return lower_lvalue_addr(l, node->e.lhs, &lt, NULL);
  }
  if (op && !strcmp(op, "deref")) {
    Type *lt = NULL;
    IrValue addr = lower_lvalue_addr(l, node, &lt, NULL);
    if (l->failed)
      return ir_none();
    if (node->type && (node->type->kind & TYPE_FUNCTION))
      return addr;
    if (is_aggregate_type(node->type))
      return addr;
    if (node->type && type_isatomic(node->type))
      return lower_atomic_load_at(l, addr, node->type, node);
    res = lower_load_typed(l, addr, node->type, node);
    if (l->failed)
      return ir_none();
    return res;
  }

  if (op && (!strcmp(op, "inc") || !strcmp(op, "dec"))) {
    Type *lhs_type;
    Field *lhs_field = NULL;
    Type *op_type = node->op_type;
    IrValue addr, old, neu, stored;
    int postfix = (node->kind == NODE_POSTFIX);
    long delta = 1;
    addr = lower_lvalue_addr_ex(l, node->e.lhs, &lhs_type, NULL, &lhs_field);
    if (l->failed)
      return ir_none();
    if (lhs_type && type_isatomic(lhs_type))
      return lower_atomic_incdec(l, node, addr, lhs_type, !strcmp(op, "dec"),
                                 postfix);
    if (!op_type) {
      fail_at(l, node, "internal error: missing increment operation type");
      return ir_none();
    }
    if (lhs_type && (lhs_type->kind & TYPE_POINTER)) {
      delta = lhs_type->ty_ptr && lhs_type->ty_ptr->size > 0
                  ? lhs_type->ty_ptr->size
                  : 1;
      old = lower_load_lvalue(l, addr, lhs_type, lhs_field, node);
      if (l->failed)
        return ir_none();
      neu = ir_temp(l->fn, IR_PTR);
      if (ir_append(l->cur, !strcmp(op, "inc") ? IR_ADD : IR_SUB, neu, old,
                    ir_imm(IR_PTR, delta)) != 0) {
        fail_at(l, node, "cannot lower increment");
        return ir_none();
      }
    } else {
      IrType ot = ir_type_of(op_type);
      IrValue old_c, neu_c, converted;
      old = lower_load_lvalue(l, addr, lhs_type, lhs_field, node);
      if (l->failed)
        return ir_none();
      old_c = convert_value(l, old, op_type, lhs_type, node);
      if (l->failed)
        return ir_none();
      neu_c = ir_temp(l->fn, ot);
      if (ir_append(l->cur, !strcmp(op, "inc") ? IR_ADD : IR_SUB, neu_c, old_c,
                    (ot == IR_S || ot == IR_D) ? float_bits_value(ot, 1.0)
                                               : ir_imm(ot, 1)) != 0) {
        fail_at(l, node, "cannot lower increment");
        return ir_none();
      }
      converted = convert_value(l, neu_c, lhs_type, op_type, node);
      if (l->failed)
        return ir_none();
      neu = converted;
    }
    if (lower_store_lvalue(l, neu, addr, lhs_type, lhs_field, node, &stored) !=
        0)
      return ir_none();
    return postfix ? old : stored;
  }

  if (op && !strcmp(op, "lognot")) {
    v = lower_truth(l, node->e.lhs);
    if (l->failed)
      return ir_none();
    res = ir_temp(l->fn, IR_W);
    if (ir_append(l->cur, IR_EQ, res, v, ir_imm(IR_W, 0)) != 0) {
      fail_at(l, node, "cannot lower logical not");
      return ir_none();
    }
    return res;
  }
  v = lower_value(l, node->e.lhs);
  if (l->failed)
    return ir_none();
  if (!op || !strcmp(op, "pos"))
    return v;
  it = ir_type_of(node->type);
  if (!strcmp(op, "neg")) {
    res = ir_temp(l->fn, it);
    if (ir_neg(l->cur, res, v) != 0) {
      fail_at(l, node, "cannot lower unary minus");
      return ir_none();
    }
    return res;
  }
  if (!strcmp(op, "bitnot")) {
    res = ir_temp(l->fn, it);
    if (ir_append(l->cur, IR_XOR, res, v, ir_imm(it, -1)) != 0) {
      fail_at(l, node, "cannot lower bitwise complement");
      return ir_none();
    }
    return res;
  }
  fail_at(l, node, "unsupported unary operator in IR lowering");
  return ir_none();
}

static IrValue lower_ternary(Lower *l, Node *node) {
  IrValue cond = lower_truth(l, node->c.cond);
  IrBlock *then_b = new_block(l), *else_b = new_block(l),
          *merge_b = new_block(l);
  IrBlock *then_pred, *else_pred;
  IrValue tv, ev, result;
  Type *rt = node->type;

  if (l->failed)
    return ir_none();
  if (!then_b || !else_b || !merge_b) {
    fail_at(l, node, "out of memory while lowering");
    return ir_none();
  }
  if (l->cur->term == IR_OPEN && ir_jnz(l->cur, cond, then_b, else_b) != 0) {
    fail_at(l, node, "cannot lower conditional expression");
    return ir_none();
  }

  if (rt && (rt->kind & TYPE_VOID)) {
    l->cur = then_b;
    (void)lower_expr(l, node->c.ifnode);
    if (l->failed)
      return ir_none();
    emit_jmp(l, merge_b);
    l->cur = else_b;
    (void)lower_expr(l, node->c.elnode);
    if (l->failed)
      return ir_none();
    emit_jmp(l, merge_b);
    l->cur = merge_b;
    return ir_none();
  }

  int agg = is_aggregate_type(rt);
  l->cur = then_b;
  tv = agg ? lower_expr(l, node->c.ifnode) : lower_value(l, node->c.ifnode);
  if (l->failed)
    return ir_none();
  emit_jmp(l, merge_b);
  then_pred = l->cur;

  l->cur = else_b;
  ev = agg ? lower_expr(l, node->c.elnode) : lower_value(l, node->c.elnode);
  if (l->failed)
    return ir_none();
  emit_jmp(l, merge_b);
  else_pred = l->cur;

  l->cur = merge_b;
  result = ir_temp(l->fn, agg ? IR_PTR : ir_type_of(rt));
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
  DecodedString decoded;
  size_t out;
  const char *name;

  if (literal_decode_string(tok ? tok->spelling : NULL, &decoded) !=
      LITERAL_OK) {
    fail_at(l, node, "invalid string literal in IR lowering");
    return ir_none();
  }
  out = decoded.wide ? decoded.bytes + 4 : decoded.bytes + 1;
  name = ir_data_string(l->module, (const char *)decoded.data, out);
  literal_decoded_string_free(&decoded);
  if (!name) {
    fail_at(l, node, "out of memory while lowering string");
    return ir_none();
  }
  return ir_global(name, IR_PTR);
}

static int atomic_width_of(const Type *vt) {
  if (!vt)
    return -1;
  if (vt->kind & TYPE_POINTER)
    return 8;
  if (TYPE_IS_INTEGER(vt) || (vt->kind & TYPE_ENUM) || vt->kind == TYPE_BOOL) {
    if (vt->size == 1 || vt->size == 2 || vt->size == 4 || vt->size == 8)
      return vt->size;
  }
  return -1;
}

static IrValue lower_atomic_order(Lower *l, Node *arg, Node *at) {
  if (!arg)
    return ir_imm(IR_W, 5);
  {
    IrValue v = lower_value(l, arg);
    if (l->failed)
      return ir_none();
    if (v.type != IR_W) {
      fail_at(l, at, "atomic memory order must have integer type");
      return ir_none();
    }
    return v;
  }
}

static int lower_atomic_call(Lower *l, const char *name, size_t nargs,
                             IrValue *args, IrType rt, IrValue *out, Node *at) {
  if (rt == IR_VOID) {
    if (ir_call(l->cur, ir_none(), name, nargs, args) != 0) {
      fail_at(l, at, "cannot lower atomic operation");
      return -1;
    }
    *out = ir_none();
    return 0;
  }
  {
    IrValue res = ir_temp(l->fn, rt);
    if (ir_call(l->cur, res, name, nargs, args) != 0) {
      fail_at(l, at, "cannot lower atomic operation");
      return -1;
    }
    *out = res;
    return 0;
  }
}

static int lower_atomic_result(Lower *l, IrValue v, Type *vt, int width,
                               IrValue *out, Node *at) {
  IrType it = ir_type_of(vt);
  if (it == IR_INVALID) {
    fail_at(l, at, "unsupported atomic result type");
    return -1;
  }
  if (it == IR_PTR) {
    IrValue copy = ir_temp(l->fn, IR_PTR);
    if (ir_append(l->cur, IR_COPY, copy, v, ir_none()) != 0) {
      fail_at(l, at, "cannot convert atomic pointer result");
      return -1;
    }
    *out = copy;
    return 0;
  }
  if (it == IR_L) {
    if (v.type == IR_L) {
      *out = v;
      return 0;
    }
    {
      IrValue copy = ir_temp(l->fn, IR_L);
      if (ir_append(l->cur, IR_COPY, copy, v, ir_none()) != 0) {
        fail_at(l, at, "cannot convert atomic result");
        return -1;
      }
      *out = copy;
      return 0;
    }
  }
  if (width < 4) {
    int shift = (4 - width) * 8;
    int sign = !(type_isunsign(vt) || vt->kind == TYPE_BOOL);
    IrValue left = ir_temp(l->fn, IR_W);
    IrValue right = ir_temp(l->fn, IR_W);
    if (v.type != IR_W) {
      IrValue tmp = ir_temp(l->fn, IR_W);
      if (ir_append(l->cur, IR_COPY, tmp, v, ir_none()) != 0) {
        fail_at(l, at, "cannot convert atomic result");
        return -1;
      }
      v = tmp;
    }
    if (ir_append(l->cur, IR_SHL, left, v, ir_imm(IR_W, shift)) != 0 ||
        ir_append(l->cur, sign ? IR_SAR : IR_SHR, right, left,
                  ir_imm(IR_W, shift)) != 0) {
      fail_at(l, at, "cannot extend atomic result");
      return -1;
    }
    *out = right;
    return 0;
  }
  *out = v;
  return 0;
}

static IrValue lower_atomic_load_at(Lower *l, IrValue addr, Type *type,
                                    Node *at) {
  int width = atomic_width_of(type);
  char name[64];
  IrValue order = ir_imm(IR_W, 5);
  IrValue args[2];
  IrValue raw, out;
  if (width < 0) {
    fail_at(l, at, "unsupported atomic operand type");
    return ir_none();
  }
  args[0] = addr;
  args[1] = order;
  snprintf(name, sizeof name, "__atomic_load_%d", width);
  if (lower_atomic_call(l, name, 2, args, width <= 4 ? IR_W : IR_L, &raw, at) !=
      0)
    return ir_none();
  if (lower_atomic_result(l, raw, type, width, &out, at) != 0)
    return ir_none();
  return out;
}

static int lower_atomic_store_at(Lower *l, IrValue val, IrValue addr,
                                 Type *type, Node *at) {
  int width = atomic_width_of(type);
  char name[64];
  IrValue args[3];
  IrValue raw;
  if (width < 0) {
    fail_at(l, at, "unsupported atomic operand type");
    return -1;
  }
  args[0] = addr;
  args[1] = val;
  args[2] = ir_imm(IR_W, 5);
  snprintf(name, sizeof name, "__atomic_store_%d", width);
  return lower_atomic_call(l, name, 3, args, IR_VOID, &raw, at);
}

static IrValue lower_atomic_fetch_at(Lower *l, const char *which, IrValue addr,
                                     Type *type, IrValue val, Node *at) {
  int width = atomic_width_of(type);
  char name[64];
  IrValue args[3];
  IrValue raw, out;
  if (width < 0) {
    fail_at(l, at, "unsupported atomic operand type");
    return ir_none();
  }
  args[0] = addr;
  args[1] = val;
  args[2] = ir_imm(IR_W, 5);
  snprintf(name, sizeof name, "__atomic_fetch_%s_%d", which, width);
  if (lower_atomic_call(l, name, 3, args, width <= 4 ? IR_W : IR_L, &raw, at) !=
      0)
    return ir_none();
  if (lower_atomic_result(l, raw, type, width, &out, at) != 0)
    return ir_none();
  return out;
}

static IrValue lower_atomic_normalize(Lower *l, IrValue v, Type *type,
                                      Node *at) {
  int width = atomic_width_of(type);
  IrValue out;
  if (width < 0) {
    fail_at(l, at, "unsupported atomic operand type");
    return ir_none();
  }
  if (lower_atomic_result(l, v, type, width, &out, at) != 0)
    return ir_none();
  return out;
}

static IrValue lower_atomic_cas_rmw(Lower *l, IrValue addr, Type *type,
                                    Type *op_type, IrOp bop, IrValue rhs,
                                    Node *at) {
  int width = atomic_width_of(type);
  IrValue expected_slot;
  IrValue old, loop_old, loop_old_c, newval_c, newval, normalized, raw, masked,
      ok;
  IrValue args[6];
  IrBlock *loop, *retry, *done;
  char name[64];
  if (width < 0) {
    fail_at(l, at, "unsupported atomic operand type");
    return ir_none();
  }
  expected_slot = lower_alloc_temp(l, (size_t)width, at);
  if (l->failed)
    return ir_none();
  old = lower_atomic_load_at(l, addr, type, at);
  if (l->failed)
    return ir_none();
  if (ir_store_width(l->cur, old, expected_slot, width) != 0) {
    fail_at(l, at, "cannot initialize atomic compare-exchange slot");
    return ir_none();
  }
  loop = new_block(l);
  retry = new_block(l);
  done = new_block(l);
  if (!loop || !retry || !done) {
    fail_at(l, at, "cannot allocate blocks for atomic operation");
    return ir_none();
  }
  if (ir_jmp(l->cur, loop) != 0) {
    fail_at(l, at, "cannot lower atomic operation");
    return ir_none();
  }
  l->cur = loop;
  loop_old = lower_load_typed(l, expected_slot, type, at);
  if (l->failed)
    return ir_none();
  loop_old_c = convert_value(l, loop_old, op_type, type, at);
  if (l->failed)
    return ir_none();
  newval_c = ir_temp(l->fn, ir_type_of(op_type));
  if (ir_append(l->cur, bop, newval_c, loop_old_c, rhs) != 0) {
    fail_at(l, at, "cannot compute atomic update");
    return ir_none();
  }
  newval = convert_value(l, newval_c, type, op_type, at);
  if (l->failed)
    return ir_none();
  args[0] = addr;
  args[1] = expected_slot;
  args[2] = newval;
  args[3] = ir_imm(IR_W, 0);
  args[4] = ir_imm(IR_W, 5);
  args[5] = ir_imm(IR_W, 5);
  snprintf(name, sizeof name, "__atomic_compare_exchange_%d", width);
  if (lower_atomic_call(l, name, 6, args, IR_W, &raw, at) != 0)
    return ir_none();
  masked = ir_temp(l->fn, IR_W);
  ok = ir_temp(l->fn, IR_W);
  if (ir_append(l->cur, IR_AND, masked, raw, ir_imm(IR_W, 0xff)) != 0 ||
      ir_append(l->cur, IR_NE, ok, masked, ir_imm(IR_W, 0)) != 0) {
    fail_at(l, at, "cannot normalize atomic compare-exchange result");
    return ir_none();
  }
  if (ir_jnz(l->cur, ok, done, retry) != 0) {
    fail_at(l, at, "cannot lower atomic retry loop");
    return ir_none();
  }
  l->cur = retry;
  emit_jmp(l, loop);
  l->cur = done;
  normalized = lower_atomic_normalize(l, newval, type, at);
  if (l->failed)
    return ir_none();
  return normalized;
}

static IrValue lower_atomic_incdec(Lower *l, Node *node, IrValue addr,
                                   Type *type, int is_dec, int postfix) {
  IrType it = ir_type_of(type);
  IrValue step, old, neu, normalized;
  long delta = 1;
  if (type->kind & TYPE_POINTER)
    delta = (type->ty_ptr && type->ty_ptr->size > 0) ? type->ty_ptr->size : 1;
  if (type->kind & TYPE_POINTER)
    step = ir_imm(IR_L, delta);
  else
    step = ir_imm(it, delta);
  old =
      lower_atomic_fetch_at(l, is_dec ? "sub" : "add", addr, type, step, node);
  if (l->failed)
    return ir_none();
  if (postfix)
    return old;
  if (type->kind & TYPE_POINTER) {
    IrValue old_l = ir_temp(l->fn, IR_L);
    IrValue new_l = ir_temp(l->fn, IR_L);
    neu = ir_temp(l->fn, IR_PTR);
    if (ir_append(l->cur, IR_COPY, old_l, old, ir_none()) != 0 ||
        ir_append(l->cur, is_dec ? IR_SUB : IR_ADD, new_l, old_l, step) != 0 ||
        ir_append(l->cur, IR_COPY, neu, new_l, ir_none()) != 0) {
      fail_at(l, node, "cannot lower atomic pointer increment");
      return ir_none();
    }
    return neu;
  }
  neu = ir_temp(l->fn, it);
  if (ir_append(l->cur, is_dec ? IR_SUB : IR_ADD, neu, old, step) != 0) {
    fail_at(l, node, "cannot lower atomic increment");
    return ir_none();
  }
  normalized = lower_atomic_normalize(l, neu, type, node);
  return normalized;
}

static IrValue lower_atomic_assign(Lower *l, Node *node, IrValue addr,
                                   Type *type) {
  const char *op = node->sem_op;
  IrValue rhs, old, result;
  IrOp bop = IR_COPY;
  if (!strcmp(op, "assign")) {
    rhs = lower_value(l, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (lower_atomic_store_at(l, rhs, addr, type, node) != 0)
      return ir_none();
    return rhs;
  }
  if (!strcmp(op, "inc") || !strcmp(op, "dec")) {
    int postfix = node->kind == NODE_POSTFIX;
    return lower_atomic_incdec(l, node, addr, type, !strcmp(op, "dec"),
                               postfix);
  }
  if (op && !strcmp(op, "add_assign"))
    bop = IR_ADD;
  else if (op && !strcmp(op, "sub_assign"))
    bop = IR_SUB;
  else if (op && !strcmp(op, "mul_assign"))
    bop = IR_MUL;
  else if (op && !strcmp(op, "div_assign"))
    bop = IR_DIV;
  else if (op && !strcmp(op, "mod_assign"))
    bop = IR_REM;
  else if (op && !strcmp(op, "shl_assign"))
    bop = IR_SHL;
  else if (op && !strcmp(op, "shr_assign"))
    bop = IR_SAR;
  else if (op && !strcmp(op, "and_assign"))
    bop = IR_AND;
  else if (op && !strcmp(op, "or_assign"))
    bop = IR_OR;
  else if (op && !strcmp(op, "xor_assign"))
    bop = IR_XOR;
  else {
    fail_at(l, node, "unsupported atomic assignment operator");
    return ir_none();
  }
  if (!node->op_type) {
    fail_at(l, node, "internal error: missing atomic operation type");
    return ir_none();
  }
  {
    Type *op_type = node->op_type;
    rhs = lower_value(l, node->e.rhs);
    if (l->failed)
      return ir_none();
    if (type->kind & TYPE_POINTER) {
      if (bop != IR_ADD && bop != IR_SUB) {
        fail_at(l, node, "unsupported atomic pointer assignment");
        return ir_none();
      }
      {
        int scale =
            (type->ty_ptr && type->ty_ptr->size > 0) ? type->ty_ptr->size : 1;
        IrValue lv = rhs, scaled = rhs;
        bop = IR_ADD;
        if (lv.type != IR_L) {
          if (lower_convert_ir(l, lv, IR_L, pred_long, node, &lv) != 0)
            return ir_none();
        }
        if (scale != 1) {
          scaled = ir_temp(l->fn, IR_L);
          if (ir_append(l->cur, IR_MUL, scaled, lv, ir_imm(IR_L, scale)) != 0) {
            fail_at(l, node, "cannot lower atomic pointer assignment");
            return ir_none();
          }
        }
        if (!strcmp(op, "sub_assign")) {
          IrValue neg = ir_temp(l->fn, IR_L);
          if (ir_append(l->cur, IR_MUL, neg, scaled, ir_imm(IR_L, -1)) != 0) {
            fail_at(l, node, "cannot lower atomic pointer assignment");
            return ir_none();
          }
          scaled = neg;
        }
        old = lower_atomic_fetch_at(l, "add", addr, type, scaled, node);
        if (l->failed)
          return ir_none();
        {
          IrValue old_l = ir_temp(l->fn, IR_L);
          IrValue new_l = ir_temp(l->fn, IR_L);
          IrValue new_ptr = ir_temp(l->fn, IR_PTR);
          if (ir_append(l->cur, IR_COPY, old_l, old, ir_none()) != 0 ||
              ir_append(l->cur, IR_ADD, new_l, old_l, scaled) != 0 ||
              ir_append(l->cur, IR_COPY, new_ptr, new_l, ir_none()) != 0) {
            fail_at(l, node, "cannot lower atomic pointer assignment");
            return ir_none();
          }
          return new_ptr;
        }
      }
    }
    if (type_is_unsigned(op_type)) {
      if (bop == IR_DIV)
        bop = IR_UDIV;
      else if (bop == IR_REM)
        bop = IR_UREM;
      else if (bop == IR_SAR)
        bop = IR_SHR;
    }
    if (!type_iseq(op_type, type))
      return lower_atomic_cas_rmw(l, addr, type, op_type, bop, rhs, node);
    if (bop == IR_ADD || bop == IR_SUB || bop == IR_AND || bop == IR_OR ||
        bop == IR_XOR) {
      const char *which = bop == IR_ADD   ? "add"
                          : bop == IR_SUB ? "sub"
                          : bop == IR_AND ? "and"
                          : bop == IR_OR  ? "or"
                                          : "xor";
      old = lower_atomic_fetch_at(l, which, addr, type, rhs, node);
      if (l->failed)
        return ir_none();
      result = ir_temp(l->fn, ir_type_of(type));
      if (ir_append(l->cur, bop, result, old, rhs) != 0) {
        fail_at(l, node, "cannot lower atomic compound assignment");
        return ir_none();
      }
      return lower_atomic_normalize(l, result, type, node);
    }
    return lower_atomic_cas_rmw(l, addr, type, op_type, bop, rhs, node);
  }
}

static IrValue lower_atomic_builtin(Lower *l, Node *node, const char *op) {
  Node *a = node->f.args;
  Node *b = a ? a->next : NULL;
  Node *c = b ? b->next : NULL;
  Node *d = c ? c->next : NULL;
  Node *e = d ? d->next : NULL;
  Type *pt;
  Type *vt;
  IrValue ptr;
  IrType it;
  int width;

  if (!strcmp(op, "thread_fence") || !strcmp(op, "signal_fence")) {
    IrValue order = lower_atomic_order(l, a, node);
    IrValue args[1];
    if (l->failed)
      return ir_none();
    args[0] = order;
    if (lower_atomic_call(l,
                          !strcmp(op, "thread_fence") ? "atomic_thread_fence"
                                                      : "atomic_signal_fence",
                          1, args, IR_VOID, &ptr, node) != 0)
      return ir_none();
    return ir_none();
  }
  if (!a || !a->type) {
    fail_at(l, node, "atomic builtin has no pointer operand");
    return ir_none();
  }
  pt = a->type;
  if (pt->kind & TYPE_ARRAY)
    vt = pt->ty_array.atype;
  else if (pt->kind & TYPE_POINTER)
    vt = pt->ty_ptr;
  else {
    fail_at(l, node, "atomic builtin operand is not a pointer");
    return ir_none();
  }
  width = atomic_width_of(vt);
  if (width < 0 || (it = ir_type_of(vt)) == IR_INVALID) {
    fail_at(l, node, "unsupported atomic operand type");
    return ir_none();
  }
  if (!strcmp(op, "is_lock_free")) {
    (void)lower_expr(l, a);
    if (l->failed)
      return ir_none();
    return ir_imm(IR_W, 1);
  }
  ptr = lower_expr(l, a);
  if (l->failed)
    return ir_none();

  if (!strcmp(op, "load")) {
    IrValue order = lower_atomic_order(l, b, node);
    IrValue args[2], raw, out;
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = order;
    {
      char name[64];
      snprintf(name, sizeof name, "__atomic_load_%d", width);
      if (lower_atomic_call(l, name, 2, args, width <= 4 ? IR_W : IR_L, &raw,
                            node) != 0)
        return ir_none();
    }
    if (lower_atomic_result(l, raw, vt, width, &out, node) != 0)
      return ir_none();
    return out;
  }

  if (!strcmp(op, "store")) {
    IrValue val, order;
    IrValue args[3];
    if (!b) {
      fail_at(l, node, "atomic store is missing a value");
      return ir_none();
    }
    val = lower_value(l, b);
    if (l->failed)
      return ir_none();
    order = lower_atomic_order(l, c, node);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = val;
    args[2] = order;
    {
      char name[64];
      snprintf(name, sizeof name, "__atomic_store_%d", width);
      if (lower_atomic_call(l, name, 3, args, IR_VOID, &ptr, node) != 0)
        return ir_none();
    }
    return ir_none();
  }

  if (!strcmp(op, "flag_clear")) {
    IrValue order = lower_atomic_order(l, b, node);
    IrValue args[3], raw;
    IrValue zero = ir_imm(IR_W, 0);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = zero;
    args[2] = order;
    if (lower_atomic_call(l, "__atomic_store_1", 3, args, IR_VOID, &raw,
                          node) != 0)
      return ir_none();
    return ir_none();
  }

  if (!strcmp(op, "flag_test_and_set")) {
    IrValue order = lower_atomic_order(l, b, node);
    IrValue args[3], raw, normalized, out;
    IrValue one = ir_imm(IR_W, 1);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = one;
    args[2] = order;
    if (lower_atomic_call(l, "__atomic_exchange_1", 3, args, IR_W, &raw,
                          node) != 0)
      return ir_none();
    if (lower_atomic_result(l, raw, vt, 1, &normalized, node) != 0)
      return ir_none();
    out = ir_temp(l->fn, IR_W);
    if (ir_append(l->cur, IR_NE, out, normalized, ir_imm(IR_W, 0)) != 0) {
      fail_at(l, node, "cannot convert atomic flag result");
      return ir_none();
    }
    return out;
  }

  if (!strcmp(op, "exchange")) {
    IrValue val, order, raw, out;
    IrValue args[3];
    if (!b) {
      fail_at(l, node, "atomic exchange is missing a value");
      return ir_none();
    }
    val = lower_value(l, b);
    if (l->failed)
      return ir_none();
    order = lower_atomic_order(l, c, node);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = val;
    args[2] = order;
    {
      char name[64];
      snprintf(name, sizeof name, "__atomic_exchange_%d", width);
      if (lower_atomic_call(l, name, 3, args, width <= 4 ? IR_W : IR_L, &raw,
                            node) != 0)
        return ir_none();
    }
    if (lower_atomic_result(l, raw, vt, width, &out, node) != 0)
      return ir_none();
    return out;
  }

  if (!strncmp(op, "fetch_", 6)) {
    IrValue val, order, raw, out;
    IrValue args[3];
    const char *which;
    if (!b) {
      fail_at(l, node, "atomic fetch operation is missing a value");
      return ir_none();
    }
    if (!strcmp(op, "fetch_add"))
      which = "add";
    else if (!strcmp(op, "fetch_sub"))
      which = "sub";
    else if (!strcmp(op, "fetch_or"))
      which = "or";
    else if (!strcmp(op, "fetch_xor"))
      which = "xor";
    else if (!strcmp(op, "fetch_and"))
      which = "and";
    else {
      fail_at(l, node, "unsupported atomic fetch operation");
      return ir_none();
    }
    val = lower_value(l, b);
    if (l->failed)
      return ir_none();
    order = lower_atomic_order(l, c, node);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = val;
    args[2] = order;
    {
      char name[64];
      snprintf(name, sizeof name, "__atomic_fetch_%s_%d", which, width);
      if (lower_atomic_call(l, name, 3, args, width <= 4 ? IR_W : IR_L, &raw,
                            node) != 0)
        return ir_none();
    }
    if (lower_atomic_result(l, raw, vt, width, &out, node) != 0)
      return ir_none();
    return out;
  }

  if (!strcmp(op, "compare_exchange")) {
    IrValue exp_ptr, desired, succ_order, fail_order, raw;
    IrValue args[6];
    if (!b || !c) {
      fail_at(l, node, "atomic compare-exchange is missing operands");
      return ir_none();
    }
    exp_ptr = lower_expr(l, b);
    if (l->failed)
      return ir_none();
    desired = lower_value(l, c);
    if (l->failed)
      return ir_none();
    succ_order = lower_atomic_order(l, d, node);
    if (l->failed)
      return ir_none();
    fail_order = lower_atomic_order(l, e ? e : d, node);
    if (l->failed)
      return ir_none();
    args[0] = ptr;
    args[1] = exp_ptr;
    args[2] = desired;
    args[3] = ir_imm(IR_W, 0);
    args[4] = succ_order;
    args[5] = fail_order;
    {
      char name[64];
      IrValue masked, result;
      snprintf(name, sizeof name, "__atomic_compare_exchange_%d", width);
      if (lower_atomic_call(l, name, 6, args, IR_W, &raw, node) != 0)
        return ir_none();
      /* libatomic returns C _Bool in AL; mask/compare so upper bits of W
         cannot leak into the IR value. */
      masked = ir_temp(l->fn, IR_W);
      result = ir_temp(l->fn, IR_W);
      if (ir_append(l->cur, IR_AND, masked, raw, ir_imm(IR_W, 0xff)) != 0 ||
          ir_append(l->cur, IR_NE, result, masked, ir_imm(IR_W, 0)) != 0) {
        fail_at(l, node, "cannot normalize atomic compare-exchange result");
        return ir_none();
      }
      return result;
    }
  }

  fail_at(l, node, "unknown atomic builtin in IR lowering");
  return ir_none();
}

/* va_list is an array on SysV, so lower_expr already yields its address.
   Windows headers typedef va_list as char*; builtins still need the address
   of the va_list object, not the pointer value it holds. */
static IrValue lower_va_list_addr(Lower *l, Node *node) {
  if (node && node->type && (node->type->kind & TYPE_POINTER)) {
    int lvalue = node->kind == NODE_IDENT || node->kind == NODE_SUBSCRIPT ||
                 node->kind == NODE_ACCESS ||
                 (node->kind == NODE_UNARY && node->sem_op &&
                  !strcmp(node->sem_op, "deref"));
    if (lvalue)
      return lower_lvalue_addr(l, node, NULL, NULL);
  }
  return lower_expr(l, node);
}

static IrValue lower_call(Lower *l, Node *node) {
  Node *arg;
  size_t nargs = 0, k = 0;
  IrValue *vals = NULL;
  IrValue result = ir_none();
  Type *decl_type = node->f.name ? node->f.name->type : NULL;
  Type *ftype = decl_type;
  const char *callee = NULL;
  const char *builtin = NULL;
  int direct = 0;
  int ret_agg = 0;
  int variadic = 0;
  size_t named = 0;
  IrValue ret_slot = ir_none();

  if (node->f.name && node->f.name->kind == NODE_IDENT) {
    const Token *nm = node->f.name->ident.name;
    if (nm && nm->spelling)
      builtin = nm->spelling;
  }
  if (builtin && !strcmp(builtin, "__builtin_offsetof")) {
    IrType it = ir_type_of(node->type);
    if (it == IR_INVALID)
      it = IR_L;
    return ir_imm(it, node->binding_id);
  }
  if (builtin && !strcmp(builtin, "__builtin_expect")) {
    Node *a = node->f.args;
    Node *b = a ? a->next : NULL;
    IrValue exp;
    if (!a || !b) {
      fail_at(l, node, "invalid builtin_expect arguments");
      return ir_none();
    }
    exp = lower_value(l, a);
    if (l->failed)
      return ir_none();
    (void)lower_value(l, b);
    if (l->failed)
      return ir_none();
    return exp;
  }
  if (builtin && !strcmp(builtin, "__builtin_constant_p"))
    return ir_imm(IR_W, 0);
  if (builtin && !strncmp(builtin, "__qcc_atomic_", 13))
    return lower_atomic_builtin(l, node, builtin + 13);
  if (builtin && !strcmp(builtin, "__builtin_va_arg")) {
    Type *target = node->operand_type;
    IrType it;
    IrValue addr, dest;
    if (!target || !node->f.args) {
      fail_at(l, node, "invalid va_arg expression in IR lowering");
      return ir_none();
    }
    it = ir_type_of(target);
    if (it != IR_W && it != IR_L && it != IR_PTR && it != IR_S && it != IR_D) {
      fail_at(l, node, "unsupported va_arg type in IR lowering");
      return ir_none();
    }
    addr = lower_va_list_addr(l, node->f.args);
    if (l->failed)
      return ir_none();
    dest = ir_temp(l->fn, it);
    if (ir_vaarg(l->cur, dest, addr) != 0) {
      fail_at(l, node, "cannot lower va_arg");
      return ir_none();
    }
    return dest;
  }
  if (builtin &&
      (!strcmp(builtin, "__builtin_va_start") ||
       !strcmp(builtin, "__va_start"))) {
    if (!node->f.args) {
      fail_at(l, node, "missing va_list argument in IR lowering");
      return ir_none();
    }
    {
      IrValue addr = lower_va_list_addr(l, node->f.args);
      if (l->failed)
        return ir_none();
      if (ir_vastart(l->cur, addr) != 0) {
        fail_at(l, node, "cannot lower va_start");
        return ir_none();
      }
    }
    return ir_none();
  }
  if (builtin && !strcmp(builtin, "__builtin_va_end")) {
    if (node->f.args)
      (void)lower_expr(l, node->f.args);
    return ir_none();
  }
  if (builtin && !strcmp(builtin, "__builtin_va_copy")) {
    Node *a = node->f.args;
    Node *b = a ? a->next : NULL;
    if (!b) {
      fail_at(l, node, "missing va_copy operand in IR lowering");
      return ir_none();
    }
    {
      IrValue dst = lower_va_list_addr(l, a);
      IrValue src;
      if (l->failed)
        return ir_none();
      src = lower_va_list_addr(l, b);
      if (l->failed)
        return ir_none();
      if (lower_memcpy(l, dst, src, pred_va_list->size, node) != 0)
        return ir_none();
    }
    return ir_none();
  }

  if (ftype && (ftype->kind & TYPE_POINTER) && ftype->ty_ptr &&
      (ftype->ty_ptr->kind & TYPE_FUNCTION))
    ftype = ftype->ty_ptr;
  if (!ftype || !(ftype->kind & TYPE_FUNCTION)) {
    fail_at(l, node, "called object is not a function in IR lowering");
    return ir_none();
  }
  if (node->f.name && node->f.name->kind == NODE_IDENT &&
      node->f.name->symbol && node->f.name->symbol->kind == SYMBOL_FUNCTION) {
    direct = 1;
    callee = node->f.name->symbol->ident ? node->f.name->symbol->ident->spelling
                                         : NULL;
  } else if (node->f.name && node->f.name->kind == NODE_IDENT) {
    builtin =
        (node->f.name->ident.name) ? node->f.name->ident.name->spelling : NULL;
    direct = 0;
  }
  for (arg = node->f.args; arg; arg = arg->next)
    nargs++;
  ret_agg = is_aggregate_type(node->type);
  variadic = ftype->ty_func.is_variadic ? 1 : 0;
  named = (ret_agg ? 1u : 0u) +
          (ftype->ty_func.has_prototype ? (size_t)ftype->param_count : 0u);
  vals = (IrValue *)calloc(nargs + (ret_agg ? 1u : 0u), sizeof *vals);
  if (!vals) {
    fail_at(l, node, "out of memory while lowering call");
    return ir_none();
  }
  if (ret_agg) {
    ret_slot = lower_alloc_temp(l, static_type_size(node->type, NULL), node);
    if (l->failed) {
      free(vals);
      return ir_none();
    }
    vals[0] = ret_slot;
  }
  for (arg = node->f.args; arg; arg = arg->next, k++) {
    size_t idx = k + (ret_agg ? 1u : 0u);
    int fixed = ftype->ty_func.has_prototype && (int)k < ftype->param_count;
    if (fixed && is_aggregate_type(ftype->param_types[k])) {
      IrValue pv = lower_expr(l, arg);
      if (l->failed) {
        free(vals);
        return ir_none();
      }
      vals[idx] = pv;
    } else {
      IrValue v = lower_value(l, arg);
      if (l->failed) {
        free(vals);
        return ir_none();
      }
      vals[idx] = v;
    }
  }
  {
    size_t total = nargs + (ret_agg ? 1u : 0u);
    if (direct) {
      if (!callee) {
        free(vals);
        fail_at(l, node, "cannot resolve callee name in IR lowering");
        return ir_none();
      }
      if (!ret_agg && node->type &&
          !(node->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
        IrType it = ir_type_of(node->type);
        if (it != IR_VOID)
          result = ir_temp(l->fn, it);
      }
      if (variadic) {
        if (ir_call_variadic(l->cur, result, callee, named, total, vals) != 0) {
          free(vals);
          fail_at(l, node, "cannot lower variadic function call");
          return ir_none();
        }
      } else {
        if (ir_call(l->cur, result, callee, total, vals) != 0) {
          free(vals);
          fail_at(l, node, "cannot lower function call");
          return ir_none();
        }
      }
    } else {
      IrValue cv = lower_expr(l, node->f.name);
      if (l->failed) {
        free(vals);
        return ir_none();
      }
      if (!ret_agg && node->type &&
          !(node->type->kind & (TYPE_STRUCT | TYPE_UNION))) {
        IrType it = ir_type_of(node->type);
        if (it != IR_VOID)
          result = ir_temp(l->fn, it);
      }
      if (variadic) {
        if (ir_call_indirect_variadic(l->cur, result, cv, named, total, vals) !=
            0) {
          free(vals);
          fail_at(l, node, "cannot lower indirect variadic call");
          return ir_none();
        }
      } else {
        if (ir_call_indirect(l->cur, result, cv, total, vals) != 0) {
          free(vals);
          fail_at(l, node, "cannot lower indirect function call");
          return ir_none();
        }
      }
    }
  }
  free(vals);
  if (ret_agg)
    return ret_slot;
  return result;
}

static IrValue lower_expr_raw(Lower *l, Node *node) {
  if (!node || l->failed)
    return ir_none();
  switch (node->kind) {
  case NODE_CONST: {
    int64_t v;
    IrType it = ir_type_of(node->type);
    const char *sp = node->v.value ? node->v.value->spelling : NULL;
    if (it == IR_S || it == IR_D) {
      double d;
      if (literal_parse_float(sp, &d) != 0) {
        fail_at(l, node, "unsupported floating constant in IR lowering");
        return ir_none();
      }
      if (it == IR_S) {
        float f = (float)d;
        uint32_t u;
        memcpy(&u, &f, sizeof u);
        v = (int64_t)u;
      } else {
        uint64_t u;
        memcpy(&u, &d, sizeof u);
        v = (int64_t)u;
      }
      return ir_imm(it, v);
    }
    if (literal_parse_int_value(sp, &v) != 0) {
      fail_at(l, node, "unsupported constant in IR lowering");
      return ir_none();
    }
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
    if (node->sem_op && !strcmp(node->sem_op, "func")) {
      const char *fname = (l->fn && l->fn->name) ? l->fn->name : "";
      const char *name = ir_data_string(l->module, fname, strlen(fname) + 1);
      if (!name) {
        fail_at(l, node, "out of memory while lowering __func__");
        return ir_none();
      }
      return ir_global(name, IR_PTR);
    }
    if (node->sem_flags & SEM_DESIGNATOR) {
      if (node->symbol && node->symbol->ident && node->symbol->ident->spelling)
        return ir_global(node->symbol->ident->spelling, IR_PTR);
      fail_at(l, node, "function designator without a symbol in IR lowering");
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
      addr = lower_global_addr(node->symbol->ident->spelling, node->symbol,
                               IR_PTR);
    } else if (node->symbol->duration == SYMBOL_DURATION_STATIC) {
      char name[128];
      const char *owned;
      local_static_name(l, node->symbol, name, sizeof name);
      owned = ir_data_lookup(l->module, name);
      if (!owned) {
        fail_at(l, node, "local static has no data definition in IR lowering");
        return ir_none();
      }
      addr = lower_global_addr(owned, node->symbol, IR_PTR);
    } else {
      fail_at(l, node, "local variable has no stack slot in IR lowering");
      return ir_none();
    }
    if (node->type &&
        (node->type->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION)))
      return addr;
    if (node->type && type_isatomic(node->type))
      return lower_atomic_load_at(l, addr, node->type, node);
    val = lower_load_typed(l, addr, node->type, node);
    if (l->failed)
      return ir_none();
    return val;
  }
  case NODE_INITIALIZER: {
    IrValue addr;
    if (!node->type) {
      fail_at(l, node, "invalid initializer expression in IR lowering");
      return ir_none();
    }
    if (node->sem_op && !strcmp(node->sem_op, "compound_literal")) {
      size_t sz = static_type_size(node->type, node);
      addr = lower_alloc_temp(l, sz, node);
      if (l->failed)
        return ir_none();
      if (lower_init_into(l, addr, node->type, node, node) != 0) {
        if (!l->failed)
          fail_at(l, node, "cannot lower compound literal");
        return ir_none();
      }
      if (!is_aggregate_type(node->type)) {
        IrValue val = lower_load_typed(l, addr, node->type, node);
        if (l->failed)
          return ir_none();
        return val;
      }
      return addr;
    }
    fail_at(l, node, "initializer list is not an expression in IR lowering");
    return ir_none();
  }
  case NODE_BINARY:
    return lower_binary(l, node);
  case NODE_ACCESS:
  case NODE_SUBSCRIPT: {
    Type *t = node->type;
    Field *field = NULL;
    IrValue addr, val;
    IrType it;
    addr = lower_lvalue_addr_ex(l, node, NULL, NULL, &field);
    if (l->failed)
      return ir_none();
    if (field && field->bitfield.length > 0)
      return lower_load_bitfield(l, addr, field, node);
    if (t && (t->kind & (TYPE_ARRAY | TYPE_STRUCT | TYPE_UNION)))
      return addr;
    if (t && type_isatomic(t))
      return lower_atomic_load_at(l, addr, t, node);
    it = ir_type_of(t);
    if (it != IR_W && it != IR_L && it != IR_PTR && it != IR_S && it != IR_D) {
      fail_at(l, node, "unsupported member/element type in IR lowering");
      return ir_none();
    }
    val = lower_load_typed(l, addr, t, node);
    if (l->failed)
      return ir_none();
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
    if (node->sem_op && strcmp(node->sem_op, "offsetof") == 0) {
      it = ir_type_of(node->type);
      if (it == IR_INVALID)
        it = IR_L;
      return ir_imm(it, node->binding_id);
    }
    if (!t && node->e.lhs)
      t = node->e.lhs->type;
    if (!t) {
      fail_at(l, node, "cannot size operand in IR lowering");
      return ir_none();
    }
    size = t->size;
    it = ir_type_of(node->type);
    if (it == IR_INVALID)
      it = IR_L;
    return ir_imm(it, size);
  }
  case NODE_TYPECAST: {
    return lower_expr(l, node->e.lhs);
  }
  default:
    fail_at(l, node, "unsupported expression in IR lowering");
    return ir_none();
  }
}

static IrValue lower_expr(Lower *l, Node *node) {
  IrValue v;
  if (!node || l->failed)
    return ir_none();
  v = lower_expr_raw(l, node);
  if (l->failed)
    return ir_none();
  if (node->conv_kind == SEM_CONV_NONE)
    return v;
  if (!node->conv_type) {
    fail_at(l, node, "internal error: conversion annotation has no target");
    return ir_none();
  }
  if (node->conv_kind == SEM_CONV_VALUE)
    return convert_value(l, v, node->conv_type, node->type, node);
  if (node->conv_kind == SEM_CONV_TRUTH)
    return to_bool(l, v, node);
  fail_at(l, node, "internal error: invalid conversion annotation");
  return ir_none();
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
      local_static_name(l, n->symbol, name, sizeof name);
      owned = ir_data_lookup(l->module, name);
      if (!owned) {
        if (emit_static_object_for(l->module, name, n->type, n->decl.init) !=
            0) {
          fail_at(l, n, "cannot define static local in IR lowering");
          return;
        }
        if (n->symbol->is_thread_local &&
            ir_data_thread_local(l->module, name) != 0) {
          fail_at(l, n, "cannot mark static local thread-local");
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
    if (is_aggregate_type(n->type) || (n->decl.init->kind == NODE_INITIALIZER &&
                                       n->decl.init->type == NULL)) {
      if (lower_init_into(l, addr, n->type, n->decl.init, n) != 0)
        return;
    } else {
      IrValue v = lower_value(l, n->decl.init);
      if (l->failed)
        return;
      if (lower_store_typed(l, v, addr, n->type, n) != 0)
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
    case NODE_IF:
      collect_switch_cases(l, ctx, n->c.ifnode);
      collect_switch_cases(l, ctx, n->c.elnode);
      break;
    case NODE_WHILE:
    case NODE_DO:
      collect_switch_cases(l, ctx, n->c.ifnode);
      break;
    case NODE_FOR:
      collect_switch_cases(l, ctx, n->loop.body);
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
  cond = lower_value(l, node->c.cond);
  if (l->failed)
    return;
  if (!node->op_type) {
    fail_at(l, node, "internal error: missing switch condition type");
    return;
  }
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
    if (push_switch_targets(l, &ctx, end_b) != 0) {
      fail_at(l, node, "out of memory while lowering switch");
      l->cur = end_b;
      free(ctx.cases);
      return;
    }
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

typedef struct AsmBuild {
  char *data;
  size_t len, cap;
} AsmBuild;

static int asm_build_add(AsmBuild *b, const char *text) {
  size_t n = text ? strlen(text) : 0;
  if (b->len + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->len + n + 1)
      cap *= 2;
    char *data = realloc(b->data, cap);
    if (!data)
      return -1;
    b->data = data;
    b->cap = cap;
  }
  if (n)
    memcpy(b->data + b->len, text, n);
  b->len += n;
  b->data[b->len] = '\0';
  return 0;
}

static int asm_build_addf(AsmBuild *b, const char *fmt, ...) {
  char small[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(small, sizeof small, fmt, ap);
  va_end(ap);
  if (n < 0)
    return -1;
  if ((size_t)n < sizeof small)
    return asm_build_add(b, small);
  char *big = malloc((size_t)n + 1);
  if (!big)
    return -1;
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  int r = asm_build_add(b, big);
  free(big);
  return r;
}

typedef struct AsmReg {
  const char *r64, *r32, *r16, *r8;
} AsmReg;

static const AsmReg asm_regs[] = {
    {"rax", "eax", "ax", "al"},
    {"rcx", "ecx", "cx", "cl"},
    {"rdx", "edx", "dx", "dl"},
    {"rbx", "ebx", "bx", "bl"},
    {"rsp", "esp", "sp", "spl"},
    {"rbp", "ebp", "bp", "bpl"},
    {"rsi", "esi", "si", "sil"},
    {"rdi", "edi", "di", "dil"},
    {"r8", "r8d", "r8w", "r8b"},
    {"r9", "r9d", "r9w", "r9b"},
    {"r10", "r10d", "r10w", "r10b"},
    {"r11", "r11d", "r11w", "r11b"},
    {"r12", "r12d", "r12w", "r12b"},
    {"r13", "r13d", "r13w", "r13b"},
    {"r14", "r14d", "r14w", "r14b"},
    {"r15", "r15d", "r15w", "r15b"},
};
#define ASM_REG_COUNT (sizeof asm_regs / sizeof asm_regs[0])

static int asm_reg_name_index(const char *name) {
  if (!name)
    return -1;
  char lower[16];
  size_t n = strlen(name);
  if (n == 0 || n >= sizeof lower)
    return -1;
  for (size_t i = 0; i <= n; i++)
    lower[i] = (char)tolower((unsigned char)name[i]);
  for (size_t i = 0; i < ASM_REG_COUNT; i++) {
    if (!strcmp(lower, asm_regs[i].r64) || !strcmp(lower, asm_regs[i].r32) ||
        !strcmp(lower, asm_regs[i].r16) || !strcmp(lower, asm_regs[i].r8))
      return (int)i;
  }
  return -1;
}

static int asm_reg_specific(char c) {
  switch (c) {
  case 'a': return 0;
  case 'b': return 3;
  case 'c': return 1;
  case 'd': return 2;
  case 'S': return 6;
  case 'D': return 7;
  default: return -1;
  }
}

enum { ASM_KIND_REG = 0, ASM_KIND_MEM = 1, ASM_KIND_IMM = 2 };

typedef struct AsmOpInfo {
  Node *expr;
  const AsmOperand *ast;
  int is_output;
  int readwrite;
  int kind;
  int reg;
  int width;
  int slot_off;
  int match;
  int64_t imm;
  char name[64];
} AsmOpInfo;

static int asm_type_width(const Type *t) {
  if (!t)
    return 0;
  if (t->kind & (TYPE_POINTER | TYPE_ARRAY))
    return 8;
  if (TYPE_IS_INTEGER(t) || t->kind == TYPE_BOOL)
    return (t->size == 1 || t->size == 2 || t->size == 4 || t->size == 8)
               ? t->size
               : (t->size <= 4 ? 4 : 8);
  return 0;
}

static int asm_alloc_reg(unsigned char *used) {
  static const int order[] = {0, 2, 1, 6, 7, 8, 9, 10, 3, 12, 13, 14, 15};
  for (size_t i = 0; i < sizeof order / sizeof order[0]; i++)
    if (!used[order[i]]) {
      used[order[i]] = 1;
      return order[i];
    }
  return -1;
}

static int asm_parse_constraint(const char *c, int output, AsmOpInfo *op,
                                unsigned char *used) {
  size_t p = 0;
  int kind = -1, spec = -1, match = -1;
  op->readwrite = 0;
  if (!c || !*c)
    return -1;
  if (c[p] == '=') {
    if (!output)
      return -1;
    p++;
  } else if (c[p] == '+') {
    if (!output)
      return -1;
    op->readwrite = 1;
    p++;
  } else if (output) {
    return -1;
  }
  while (c[p] && strchr("&%?#!*", c[p]))
    p++;
  for (; c[p]; p++) {
    char ch = c[p];
    if (ch == 'a' || ch == 'b' || ch == 'c' || ch == 'd' || ch == 'S' ||
        ch == 'D') {
      spec = asm_reg_specific(ch);
      kind = ASM_KIND_REG;
    } else if (ch == 'r' || ch == 'g' || ch == 'q' || ch == 'l' || ch == 'R' ||
               ch == 'p') {
      kind = ASM_KIND_REG;
    } else if (ch == 'm' || ch == 'o' || ch == 'V') {
      if (kind < 0)
        kind = ASM_KIND_MEM;
    } else if (ch == 'i' || ch == 'n' || ch == 'I' || ch == 'J' ||
               ch == 'K' || ch == 'L' || ch == 'M' || ch == 'N' ||
               ch == 'O' || ch == 'P') {
      if (kind < 0)
        kind = ASM_KIND_IMM;
    } else if (ch >= '0' && ch <= '9') {
      int v = 0;
      while (c[p] >= '0' && c[p] <= '9') {
        v = v * 10 + (c[p] - '0');
        p++;
      }
      p--;
      match = v;
      kind = ASM_KIND_REG;
    } else if (ch == 'x' || ch == 'Y' || ch == 'v' || ch == 'X') {
      return -1;
    }
  }
  if (kind < 0)
    return -1;
  if (output && match >= 0)
    return -1;
  if (!output && match < 0 && kind == ASM_KIND_IMM) {
    int64_t imm;
    if (eval_const_int(op->expr, &imm) != 0)
      return -1;
    op->imm = imm;
  }
  op->kind = kind;
  op->match = match;
  if (kind == ASM_KIND_REG) {
    if (match < 0) {
      if (spec >= 0) {
        if (used[spec])
          return -1;
        op->reg = spec;
        used[spec] = 1;
      } else {
        op->reg = asm_alloc_reg(used);
        if (op->reg < 0)
          return -1;
      }
    }
  } else if (kind == ASM_KIND_MEM) {
    op->reg = asm_alloc_reg(used);
    if (op->reg < 0)
      return -1;
  }
  return 0;
}

static int asm_find_named(const AsmOpInfo *ops, size_t n, const char *name) {
  for (size_t i = 0; i < n; i++)
    if (ops[i].name[0] && !strcmp(ops[i].name, name))
      return (int)i;
  return -1;
}

static int asm_format_operand(const AsmOpInfo *ops, size_t n, int index,
                              int width_override, char *out, size_t cap) {
  if (index < 0 || (size_t)index >= n)
    return -1;
  const AsmOpInfo *op = &ops[index];
  if (op->kind == ASM_KIND_REG) {
    int w = width_override ? width_override : op->width;
    const char *name = w == 8 ? asm_regs[op->reg].r64
                    : w == 4 ? asm_regs[op->reg].r32
                    : w == 2 ? asm_regs[op->reg].r16
                             : asm_regs[op->reg].r8;
    snprintf(out, cap, "%%%s", name);
  } else if (op->kind == ASM_KIND_MEM) {
    snprintf(out, cap, "(%%%s)", asm_regs[op->reg].r64);
  } else {
    snprintf(out, cap, "$%lld", (long long)op->imm);
  }
  return 0;
}

static int asm_build_template(const AsmOpInfo *ops, size_t n, const char *tmpl,
                              size_t serial, AsmBuild *out) {
  for (size_t i = 0; tmpl && tmpl[i];) {
    if (tmpl[i] != '%') {
      char one[2] = {tmpl[i], 0};
      if (asm_build_add(out, one) != 0)
        return -1;
      i++;
      continue;
    }
    if (tmpl[i + 1] == '%') {
      if (asm_build_add(out, "%") != 0)
        return -1;
      i += 2;
      continue;
    }
    if (tmpl[i + 1] == '=') {
      if (asm_build_addf(out, "%zu", serial) != 0)
        return -1;
      i += 2;
      continue;
    }
    size_t j = i + 1;
    int width = 0;
    if (tmpl[j] == 'b')
      width = 1;
    else if (tmpl[j] == 'w' || tmpl[j] == 'h')
      width = 2;
    else if (tmpl[j] == 'k')
      width = 4;
    else if (tmpl[j] == 'q')
      width = 8;
    if (width)
      j++;
    int index = -1;
    if (tmpl[j] == '[') {
      size_t start = ++j;
      while (tmpl[j] && tmpl[j] != ']')
        j++;
      if (tmpl[j] != ']')
        return -1;
      char name[64];
      size_t len = j - start;
      if (len >= sizeof name)
        return -1;
      memcpy(name, tmpl + start, len);
      name[len] = '\0';
      index = asm_find_named(ops, n, name);
      if (index < 0)
        return -1;
      j++;
    } else if (isdigit((unsigned char)tmpl[j])) {
      int v = 0;
      while (isdigit((unsigned char)tmpl[j])) {
        v = v * 10 + (tmpl[j] - '0');
        j++;
      }
      index = v;
    } else {
      if (asm_build_add(out, "%") != 0)
        return -1;
      i++;
      continue;
    }
    char sub[64];
    if (asm_format_operand(ops, n, index, width, sub, sizeof sub) != 0)
      return -1;
    if (asm_build_add(out, sub) != 0)
      return -1;
    i = j;
  }
  return 0;
}

static int asm_emit_load(AsmBuild *b, int kind, int reg, int width, int off) {
  if (kind == ASM_KIND_MEM)
    return asm_build_addf(b, "\tmovq %d(%%r11), %%%s\n", off,
                          asm_regs[reg].r64);
  if (width == 8)
    return asm_build_addf(b, "\tmovq %d(%%r11), %%%s\n", off,
                          asm_regs[reg].r64);
  if (width == 4)
    return asm_build_addf(b, "\tmovl %d(%%r11), %%%s\n", off,
                          asm_regs[reg].r32);
  if (width == 2)
    return asm_build_addf(b, "\tmovzwl %d(%%r11), %%%s\n", off,
                          asm_regs[reg].r32);
  return asm_build_addf(b, "\tmovzbl %d(%%r11), %%%s\n", off,
                        asm_regs[reg].r32);
}

static int asm_emit_store(AsmBuild *b, int reg, int width, int off) {
  if (width == 8)
    return asm_build_addf(b, "\tmovq %%%s, %d(%%r11)\n",
                          asm_regs[reg].r64, off);
  if (width == 4)
    return asm_build_addf(b, "\tmovl %%%s, %d(%%r11)\n",
                          asm_regs[reg].r32, off);
  if (width == 2)
    return asm_build_addf(b, "\tmovw %%%s, %d(%%r11)\n",
                          asm_regs[reg].r16, off);
  return asm_build_addf(b, "\tmovb %%%s, %d(%%r11)\n",
                        asm_regs[reg].r8, off);
}

static IrValue lower_asm_slot(Lower *l, IrValue block, int off, Node *node) {
  IrValue addr = ir_temp(l->fn, IR_PTR);
  if (ir_append(l->cur, IR_ADD, addr, block,
               ir_imm(IR_PTR, (int64_t)off)) != 0) {
    fail_at(l, node, "cannot address inline asm operand slot");
    return ir_none();
  }
  return addr;
}

static void lower_asm_statement(Lower *l, Node *node) {
  AsmStmt *stmt = node->asmstmt;
  size_t nout, nin, nops;
  AsmOpInfo *ops = NULL;
  unsigned char used[ASM_REG_COUNT] = {0};
  IrValue *out_addr = NULL;
  Type **out_type = NULL;
  Field **out_field = NULL;
  IrValue block = ir_none();
  AsmBuild body = {0};
  char helper[64];
  size_t serial;
  if (!stmt) {
    fail_at(l, node, "invalid inline asm statement");
    return;
  }
  nout = stmt->noutputs;
  nin = stmt->ninputs;
  nops = nout + nin;
  used[4] = used[5] = used[11] = 1; /* rsp, rbp, r11 base pointer */
  for (size_t k = 0; k < stmt->nclobbers; k++) {
    const char *c = stmt->clobbers[k];
    if (!c || !strcmp(c, "memory") || !strcmp(c, "cc") ||
        !strcmp(c, "dirflag") || !strcmp(c, "fpsr") ||
        !strcmp(c, "flags"))
      continue;
    if (!strncmp(c, "xmm", 3) || !strncmp(c, "ymm", 3) || !strncmp(c, "zmm", 3))
      continue;
    int ri = asm_reg_name_index(c);
    if (ri >= 0)
      used[ri] = 1;
  }
  if (nops) {
    ops = calloc(nops, sizeof *ops);
    if (!ops) {
      fail_at(l, node, "out of memory in inline asm");
      return;
    }
  }
  for (size_t k = 0; k < nout; k++) {
    AsmOperand *ao = &stmt->outputs[k];
    AsmOpInfo *op = &ops[k];
    op->expr = ao->expr;
    op->ast = ao;
    op->is_output = 1;
    op->slot_off = (int)(k * 8);
    if (ao->name)
      snprintf(op->name, sizeof op->name, "%s", ao->name);
    op->width = asm_type_width(ao->expr ? ao->expr->type : NULL);
    if (op->width <= 0) {
      fail_at(l, node, "unsupported inline asm operand type");
      goto done;
    }
    if (asm_parse_constraint(ao->constraint, 1, op, used) != 0) {
      fail_at(l, node, "unsupported inline asm output constraint '%s'",
              ao->constraint ? ao->constraint : "");
      goto done;
    }
  }
  for (size_t k = 0; k < nin; k++) {
    AsmOperand *ao = &stmt->inputs[k];
    AsmOpInfo *op = &ops[nout + k];
    op->expr = ao->expr;
    op->ast = ao;
    op->is_output = 0;
    op->slot_off = (int)((nout + k) * 8);
    if (ao->name)
      snprintf(op->name, sizeof op->name, "%s", ao->name);
    op->width = asm_type_width(ao->expr ? ao->expr->type : NULL);
    if (op->width <= 0) {
      fail_at(l, node, "unsupported inline asm operand type");
      goto done;
    }
    if (asm_parse_constraint(ao->constraint, 0, op, used) != 0) {
      if (op->ast && op->ast->constraint && op->ast->constraint[0] >= '0' &&
          op->ast->constraint[0] <= '9') {
        int m = atoi(op->ast->constraint);
        if (m >= 0 && (size_t)m < nout && ops[m].kind == ASM_KIND_REG) {
          op->kind = ASM_KIND_REG;
          op->match = m;
          op->reg = ops[m].reg;
        } else {
          fail_at(l, node, "invalid matching constraint in inline asm");
          goto done;
        }
      } else if (op->ast && op->ast->constraint && op->ast->constraint[0] >= 'i' &&
                 op->ast->constraint[0] <= 'n') {
        fail_at(l, node, "inline asm immediate operand is not constant");
        goto done;
      } else {
        fail_at(l, node, "unsupported inline asm input constraint '%s'",
                ao->constraint ? ao->constraint : "");
        goto done;
      }
    } else if (op->match >= 0) {
      int m = op->match;
      if (m >= 0 && (size_t)m < nout && ops[m].kind == ASM_KIND_REG) {
        op->reg = ops[m].reg;
      } else if (m >= 0 && (size_t)m < nout && ops[m].kind == ASM_KIND_MEM) {
        op->kind = ASM_KIND_MEM;
        op->reg = ops[m].reg;
      } else {
        fail_at(l, node, "invalid matching constraint in inline asm");
        goto done;
      }
    }
  }
  serial = l->asm_counter++;
  snprintf(helper, sizeof helper, "__qcc_asm_%zu", serial);
  if (asm_build_addf(&body,
        "\t.text\n\t.local %s\n\t.type %s, @function\n%s:\n"
        "\tpushq %%rbp\n\tmovq %%rsp, %%rbp\n"
        "\tpushq %%rbx\n\tpushq %%r12\n\tpushq %%r13\n"
        "\tpushq %%r14\n\tpushq %%r15\n\tsubq $8, %%rsp\n"
        "\tmovq %%rdi, -48(%%rbp)\n\tmovq %%rdi, %%r11\n",
        helper, helper, helper) != 0) {
    fail_at(l, node, "out of memory in inline asm");
    goto done;
  }
  for (size_t k = 0; k < nops; k++) {
    AsmOpInfo *op = &ops[k];
    if (op->is_output && !op->readwrite && op->kind != ASM_KIND_MEM)
      continue;
    if (op->kind == ASM_KIND_IMM)
      continue;
    if (op->is_output && op->kind == ASM_KIND_MEM)
      continue;
    if (asm_emit_load(&body, op->kind, op->reg, op->width, op->slot_off) != 0) {
      fail_at(l, node, "out of memory in inline asm");
      goto done;
    }
  }
  for (size_t k = 0; k < nout; k++) {
    AsmOpInfo *op = &ops[k];
    if (op->kind == ASM_KIND_MEM &&
        asm_emit_load(&body, op->kind, op->reg, op->width, op->slot_off) != 0) {
      fail_at(l, node, "out of memory in inline asm");
      goto done;
    }
  }
  if (asm_build_template(ops, nops, stmt->tmpl, serial, &body) != 0 ||
      asm_build_addf(&body, "\n\tmovq -48(%%rbp), %%r11\n") != 0) {
    fail_at(l, node, "invalid operand reference in inline asm");
    goto done;
  }
  for (size_t k = 0; k < nout; k++) {
    AsmOpInfo *op = &ops[k];
    if (op->kind == ASM_KIND_REG &&
        asm_emit_store(&body, op->reg, op->width, op->slot_off) != 0) {
      fail_at(l, node, "out of memory in inline asm");
      goto done;
    }
  }
  if (asm_build_add(&body, "\taddq $8, %rsp\n\tpopq %r15\n\tpopq %r14\n"
                           "\tpopq %r13\n\tpopq %r12\n\tpopq %rbx\n"
                           "\tleave\n\tret\n") != 0 ||
      ir_add_asm_helper(l->module, helper, body.data) != 0) {
    fail_at(l, node, "out of memory in inline asm");
    goto done;
  }
  if (nops) {
    block = lower_alloc_temp(l, nops * 8, node);
    if (l->failed)
      goto done;
    out_addr = calloc(nout ? nout : 1, sizeof *out_addr);
    out_type = calloc(nout ? nout : 1, sizeof *out_type);
    out_field = calloc(nout ? nout : 1, sizeof *out_field);
    if (!out_addr || !out_type || !out_field) {
      fail_at(l, node, "out of memory in inline asm");
      goto done;
    }
  }
  for (size_t k = 0; k < nout; k++) {
    AsmOpInfo *op = &ops[k];
    Type *lt = NULL;
    Field *lf = NULL;
    IrValue addr = lower_lvalue_addr_ex(l, op->expr, &lt, NULL, &lf);
    if (l->failed)
      goto done;
    out_addr[k] = addr;
    out_type[k] = lt ? lt : op->expr->type;
    out_field[k] = lf;
    if (op->kind == ASM_KIND_MEM) {
      IrValue slot = lower_asm_slot(l, block, op->slot_off, node);
      if (l->failed || ir_store_width(l->cur, addr, slot, 8) != 0) {
        fail_at(l, node, "cannot store inline asm memory operand");
        goto done;
      }
    } else if (op->kind == ASM_KIND_REG && op->readwrite) {
      IrValue val = lower_load_lvalue(l, addr, out_type[k], lf, node);
      IrValue slot = lower_asm_slot(l, block, op->slot_off, node);
      if (l->failed || ir_store_width(l->cur, val, slot, op->width) != 0) {
        fail_at(l, node, "cannot store inline asm input value");
        goto done;
      }
    }
  }
  for (size_t k = 0; k < nin; k++) {
    AsmOpInfo *op = &ops[nout + k];
    if (op->kind == ASM_KIND_IMM)
      continue;
    IrValue slot = lower_asm_slot(l, block, op->slot_off, node);
    if (l->failed)
      goto done;
    if (op->kind == ASM_KIND_MEM) {
      IrValue val = lower_expr(l, op->expr);
      IrValue tmp;
      if (l->failed)
        goto done;
      tmp = lower_alloc_temp(l, 8, node);
      if (l->failed || ir_store_width(l->cur, val, tmp, op->width) != 0 ||
          ir_store_width(l->cur, tmp, slot, 8) != 0) {
        fail_at(l, node, "cannot store inline asm memory operand");
        goto done;
      }
    } else {
      IrValue val = lower_expr(l, op->expr);
      if (l->failed || ir_store_width(l->cur, val, slot, op->width) != 0) {
        fail_at(l, node, "cannot store inline asm input value");
        goto done;
      }
    }
  }
  {
    IrValue args[1];
    args[0] = block;
    if (ir_call(l->cur, ir_none(), helper, nops ? 1 : 0,
                nops ? args : NULL) != 0) {
      fail_at(l, node, "cannot lower inline asm statement");
      goto done;
    }
  }
  for (size_t k = 0; k < nout; k++) {
    AsmOpInfo *op = &ops[k];
    if (op->kind == ASM_KIND_MEM)
      continue;
    IrValue slot = lower_asm_slot(l, block, op->slot_off, node);
    IrValue val = lower_load_typed(l, slot, out_type[k], node);
    IrValue stored;
    if (l->failed || lower_store_lvalue(l, val, out_addr[k], out_type[k],
                                        out_field[k], node, &stored) != 0) {
      fail_at(l, node, "cannot store inline asm output value");
      goto done;
    }
  }
done:
  free(out_addr);
  free(out_type);
  free(out_field);
  free(ops);
  free(body.data);
}

static void lower_stmt(Lower *l, Node *node) {
  if (!node || l->failed)
    return;

  switch (node->kind) {
  case NODE_NULL:
    return;
  case NODE_ASM:
    lower_asm_statement(l, node);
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
      if (is_aggregate_type(l->return_type)) {
        IrValue src = lower_expr(l, node->c.cond);
        if (l->failed)
          return;
        if (lower_memcpy(l, l->sret_addr, src,
                         static_type_size(l->return_type, NULL), node) != 0)
          return;
        if (lower_stack_guard_check(l, node) != 0)
          return;
        if (ir_ret(l->cur, ir_none()) != 0)
          fail_at(l, node, "cannot lower return statement");
      } else {
        IrValue v = lower_value(l, node->c.cond);
        if (l->failed)
          return;
        if (lower_stack_guard_check(l, node) != 0)
          return;
        if (ir_ret(l->cur, v) != 0)
          fail_at(l, node, "cannot lower return statement");
      }
    } else {
      if (lower_stack_guard_check(l, node) != 0)
        return;
      if (ir_ret(l->cur, ir_none()) != 0)
        fail_at(l, node, "cannot lower return statement");
    }
    return;
  }
  case NODE_PROTOTYPE:
    return;
  case NODE_OBJECT:
    if ((node->storage_class & 3) == 3)
      return;
    lower_object(l, node);
    return;
  case NODE_IF: {
    IrValue cond = lower_truth(l, node->c.cond);
    IrBlock *then_b = new_block(l);
    IrBlock *else_b = node->c.elnode ? new_block(l) : NULL;
    IrBlock *merge_b = new_block(l);
    if (l->failed)
      return;
    if (!then_b || !merge_b || (node->c.elnode && !else_b)) {
      fail_at(l, node, "out of memory while lowering if statement");
      return;
    }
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
    IrBlock *cond_b = new_block(l), *body_b = new_block(l),
            *end_b = new_block(l);
    if (!cond_b || !body_b || !end_b) {
      fail_at(l, node, "out of memory while lowering while statement");
      return;
    }
    emit_jmp(l, cond_b);
    l->cur = cond_b;
    IrValue cond = lower_truth(l, node->c.cond);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN && ir_jnz(l->cur, cond, body_b, end_b) != 0) {
      fail_at(l, node, "cannot lower while condition");
      return;
    }
    if (push_loop_targets(l, end_b, cond_b) != 0) {
      fail_at(l, node, "out of memory while lowering while statement");
      return;
    }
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
    IrBlock *body_b = new_block(l), *cond_b = new_block(l),
            *end_b = new_block(l);
    if (!body_b || !cond_b || !end_b) {
      fail_at(l, node, "out of memory while lowering do statement");
      return;
    }
    emit_jmp(l, body_b);
    if (push_loop_targets(l, end_b, cond_b) != 0) {
      fail_at(l, node, "out of memory while lowering do statement");
      return;
    }
    l->cur = body_b;
    lower_stmt(l, node->c.ifnode);
    if (!l->failed && l->cur->term == IR_OPEN)
      emit_jmp(l, cond_b);
    l->break_depth--;
    l->continue_depth--;
    if (l->failed)
      return;
    l->cur = cond_b;
    IrValue cond = lower_truth(l, node->c.cond);
    if (l->failed)
      return;
    if (l->cur->term == IR_OPEN && ir_jnz(l->cur, cond, body_b, end_b) != 0) {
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
      IrValue cond = lower_truth(l, node->loop.cond);
      if (l->failed)
        return;
      if (l->cur->term == IR_OPEN && ir_jnz(l->cur, cond, body_b, end_b) != 0) {
        fail_at(l, node, "cannot lower for condition");
        return;
      }
    } else {
      emit_jmp(l, body_b);
    }
    if (push_loop_targets(l, end_b, step_b) != 0) {
      fail_at(l, node, "out of memory while lowering for statement");
      return;
    }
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
    if (l->cur->term != IR_OPEN && n->kind != NODE_LABEL &&
        n->kind != NODE_CASE && n->kind != NODE_DEFAULT)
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
  int returns_aggregate = is_aggregate_type(rtype);
  rir = returns_aggregate ? IR_VOID : ir_type_of(rtype);
  if (rir != IR_VOID && rir != IR_W && rir != IR_L && rir != IR_PTR &&
      rir != IR_S && rir != IR_D) {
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
  l->has_sret = returns_aggregate;
  l->sret_addr = ir_none();
  l->stack_guard_active = 0;
  l->stack_guard_slot = ir_none();
  if (ftype->ty_func.is_variadic)
    ir_set_variadic(fn, 1);
  if (node->symbol && node->symbol->linkage == SYMBOL_LINKAGE_INTERNAL)
    ir_set_export(fn, 0);
  if (returns_aggregate) {
    if (ir_param(fn, "__qcc_sret", IR_PTR, &l->sret_addr) != 0) {
      fail_at(l, node, "cannot create return slot parameter in IR lowering");
      return -1;
    }
  }
  l->cur = NULL;
  l->entry = NULL;
  l->slots = NULL;
  l->slot_count = l->slot_cap = 0;
  l->slot_index = NULL;
  l->slot_index_cap = 0;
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
    pt = is_aggregate_type(param->type) ? IR_PTR : ir_type_of(param->type);
    pname = param->decl.name ? param->decl.name->spelling : NULL;
    if ((pt != IR_W && pt != IR_L && pt != IR_PTR && pt != IR_S &&
         pt != IR_D) ||
        !pname) {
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
  {
    ConfigSsp ssp = l->unit ? l->unit->config.stack_protector : CONFIG_SSP_NONE;
    l->stack_guard_active = ssp != CONFIG_SSP_NONE;
  }

  collect_locals(l, node->decl.body);
  if (l->failed)
    return -1;

  {
    size_t nparams = ir_param_count(fn);
    const IrParam **lookup = NULL;

    if (nparams > 0) {
      lookup = malloc(nparams * sizeof *lookup);
      if (!lookup) {
        fail_at(l, node, "out of memory while lowering");
        return -1;
      }
      for (size_t pi = 0; pi < nparams; pi++)
        lookup[pi] = ir_param_at(fn, pi);
    }
    for (param = node->decl.params; param; param = param->next) {
      int id;
      IrValue addr, pv;
      Node *p = param;
      pv = ir_none();
      for (size_t pi = 0; pi < nparams; pi++) {
        const IrParam *ip = lookup[pi];
        const char *pn = p->decl.name ? p->decl.name->spelling : "";
        if (ip && !strcmp(ip->name, pn)) {
          pv = ip->value;
          break;
        }
      }
      id = (param->symbol && param->symbol->id) ? param->symbol->id
                                                : param->binding_id;
      if (is_aggregate_type(param->type)) {
        size_t bytes = static_type_size(param->type, NULL);
        int alloc = (int)((bytes + 15u) & ~15u);
        if (alloc <= 0)
          alloc = 16;
        addr = ir_temp(fn, IR_PTR);
        if (ir_alloc(entry, addr, alloc) != 0 || slot_add(l, id, addr) != 0) {
          fail_at(l, param,
                  "cannot allocate aggregate parameter in IR lowering");
          free(lookup);
          return -1;
        }
        if (lower_memcpy(l, addr, pv, bytes, param) != 0) {
          free(lookup);
          return -1;
        }
      } else {
        IrType it = ir_type_of(param->type);
        int size = it == IR_W || it == IR_S ? 4 : 8;
        addr = ir_temp(fn, IR_PTR);
        if (ir_alloc(entry, addr, size) != 0 || slot_add(l, id, addr) != 0 ||
            ir_store_width(entry, pv, addr,
                           param->type->size > 0 ? param->type->size : size) !=
                0) {
          fail_at(l, param, "cannot store parameter in IR lowering");
          free(lookup);
          return -1;
        }
      }
    }
    free(lookup);
  }

  if (lower_stack_guard_entry(l, entry, node) != 0)
    return -1;

  if (node->decl.body) {
    if (node->decl.body->kind == NODE_BLOCK)
      lower_stmt_list(l, node->decl.body->c.ifnode);
    else
      lower_stmt(l, node->decl.body);
  }
  if (l->failed)
    return -1;

  if (l->cur->term == IR_OPEN) {
    if (lower_stack_guard_check(l, node) != 0)
      return -1;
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

  lower_state_clear(l);
  return 0;
}

typedef struct DataPatchLocal {
  size_t offset;
  char *symbol;
  int64_t addend;
  struct DataPatchLocal *next;
} DataPatchLocal;

typedef struct StaticInitCtx {
  IrModule *module;
  unsigned char *bytes;
  size_t size;
  DataPatchLocal *patches;
  int failed;
  size_t *anon_counter;
} StaticInitCtx;

static int static_array_count(Type *elem, Node *init) {
  int max = 0, cursor = 0;
  Node *elt;
  if (!init)
    return elem && elem->size ? 1 : 0;
  if (init->kind == NODE_STRING && elem && elem->size == 1 &&
      TYPE_IS_INTEGER(elem)) {
    DecodedString decoded;
    int count;
    if (literal_decode_string(init->v.value ? init->v.value->spelling : NULL,
                              &decoded) != LITERAL_OK ||
        decoded.wide) {
      literal_decoded_string_free(&decoded);
      return 0;
    }
    count = (int)decoded.units + 1;
    literal_decoded_string_free(&decoded);
    return count;
  }
  if (init->kind == NODE_STRING && elem && elem->size == 4 &&
      TYPE_IS_INTEGER(elem) && init->v.value && init->v.value->spelling &&
      init->v.value->spelling[0] == 'L') {
    DecodedString decoded;
    int count;
    if (literal_decode_string(init->v.value->spelling, &decoded) !=
            LITERAL_OK ||
        !decoded.wide) {
      literal_decoded_string_free(&decoded);
      return 0;
    }
    count = (int)decoded.units + 1;
    literal_decoded_string_free(&decoded);
    return count;
  }
  if (init->kind != NODE_INITIALIZER)
    return 1;
  for (elt = init->init.elements; elt; elt = elt->next) {
    int idx = cursor;
    Node *des = elt->init.designators;
    if (des && des->kind == NODE_SUBSCRIPT) {
      int64_t iv = 0;
      if (eval_const_int(des->e.lhs, &iv) == 0 && iv >= 0)
        idx = (int)iv;
    }
    if (idx + 1 > max)
      max = idx + 1;
    cursor = idx + 1;
  }
  return max;
}

static size_t static_type_size(Type *type, Node *init) {
  if (!type)
    return 0;
  if (type->kind & TYPE_ARRAY) {
    int len = type->ty_array.length;
    size_t elem = static_type_size(type->ty_array.atype, NULL);
    if (elem == 0 && type->ty_array.atype)
      elem =
          (size_t)(type->ty_array.atype->size > 0 ? type->ty_array.atype->size
                                                  : 1);
    if (len <= 0)
      len = static_array_count(type->ty_array.atype, init);
    return elem * (size_t)(len > 0 ? len : 0);
  }
  if (type->size > 0)
    return (size_t)type->size;
  return 0;
}

static void static_patch_add(StaticInitCtx *ctx, size_t offset,
                             const char *symbol, int64_t addend) {
  DataPatchLocal *p;
  if (!ctx || !symbol)
    return;
  p = (DataPatchLocal *)calloc(1, sizeof *p);
  if (!p) {
    ctx->failed = 1;
    return;
  }
  p->symbol = strdup(symbol);
  if (!p->symbol) {
    free(p);
    ctx->failed = 1;
    return;
  }
  p->offset = offset;
  p->addend = addend;
  p->next = ctx->patches;
  ctx->patches = p;
}

static void static_write_le(StaticInitCtx *ctx, size_t offset, int width,
                            int64_t value) {
  unsigned long long u = (unsigned long long)value;
  if (!ctx || offset + (size_t)width > ctx->size) {
    if (ctx)
      ctx->failed = 1;
    return;
  }
  for (int i = 0; i < width; i++) {
    ctx->bytes[offset + (size_t)i] = (unsigned char)((u >> (8 * i)) & 0xffu);
  }
}

/* Single release point for a static-initializer context's patch list. */
static void static_init_clear(StaticInitCtx *ctx) {
  DataPatchLocal *patch;
  while (ctx && ctx->patches) {
    patch = ctx->patches;
    ctx->patches = patch->next;
    free(patch->symbol);
    free(patch);
  }
}

static int static_write_bitfield(StaticInitCtx *ctx, const Field *field,
                                 Node *init, size_t offset) {
  int width, boff, base_bits;
  int64_t v = 0;
  Node *n = init;
  if (!ctx || !field || !field->type)
    return -1;
  width = field->bitfield.length;
  boff = field->bitfield.offset;
  base_bits = field->type->size > 0 ? field->type->size * 8 : 32;
  if (width <= 0 || width > 64 || boff < 0 || boff + width > base_bits)
    return -1;
  while (n && n->kind == NODE_INITIALIZER) {
    Node *elt = n->init.elements;
    while (elt && !elt->init.value)
      elt = elt->next;
    if (!elt)
      return 0;
    n = elt->init.value;
  }
  if (eval_const_int(n, &v) != 0)
    return -1;
  for (int i = 0; i < width; i++) {
    int absbit = boff + i;
    size_t idx = offset + (size_t)(absbit / 8);
    int bit = absbit % 8;
    if (idx >= ctx->size)
      return -1;
    if ((((unsigned long long)v >> i) & 1ULL) != 0)
      ctx->bytes[idx] |= (unsigned char)(1u << bit);
    else
      ctx->bytes[idx] &= (unsigned char)~(1u << bit);
  }
  return 0;
}

static int static_write_designator(StaticInitCtx *ctx, Type *type, Node *value,
                                   size_t offset, Node *des);
static int static_write_value(StaticInitCtx *ctx, Type *type, Node *init,
                              size_t offset);

static int static_write_designator(StaticInitCtx *ctx, Type *type, Node *value,
                                   size_t offset, Node *des) {
  if (!des)
    return static_write_value(ctx, type, value, offset);
  if (des->kind == NODE_ACCESS) {
    int foff = 0;
    Field *field;
    if (!type || !(type->kind & (TYPE_STRUCT | TYPE_UNION)))
      return -1;
    field = lower_find_field(type, des->access.member, &foff);
    if (!field)
      return -1;
    if (field->bitfield.length > 0) {
      if (des->next)
        return -1;
      return static_write_bitfield(ctx, field, value, offset + (size_t)foff);
    }
    return static_write_designator(ctx, field->type, value,
                                   offset + (size_t)foff, des->next);
  }
  if (des->kind == NODE_SUBSCRIPT) {
    int64_t iv = 0;
    Type *elem;
    size_t es;
    if (!type || !(type->kind & TYPE_ARRAY))
      return -1;
    if (eval_const_int(des->e.lhs, &iv) != 0 || iv < 0)
      return -1;
    elem = type->ty_array.atype;
    es = static_type_size(elem, NULL);
    if (es == 0 && elem)
      es = (size_t)(elem->size > 0 ? elem->size : 1);
    if (type->ty_array.length > 0 && iv >= type->ty_array.length)
      return -1;
    return static_write_designator(ctx, elem, value, offset + (size_t)iv * es,
                                   des->next);
  }
  return -1;
}

static int emit_anon_static(StaticInitCtx *ctx, Type *type, Node *init,
                            const char **sym_out);

static int static_lvalue_addr(StaticInitCtx *ctx, Node *node,
                              const char **sym_out, int64_t *off_out) {
  Node *n = node;
  while (n && n->kind == NODE_TYPECAST && n->e.lhs)
    n = n->e.lhs;
  if (!n)
    return -1;
  if (n->kind == NODE_IDENT) {
    Symbol *sym = n->symbol;
    if (!sym || !sym->ident || !sym->ident->spelling)
      return -1;
    if (sym->duration == SYMBOL_DURATION_AUTOMATIC &&
        sym->kind == SYMBOL_OBJECT)
      return -1;
    *sym_out = sym->ident->spelling;
    *off_out = 0;
    return 0;
  }
  if (n->kind == NODE_UNARY && n->sem_op && strcmp(n->sem_op, "addr") == 0)
    return static_lvalue_addr(ctx, n->e.lhs, sym_out, off_out);
  if (n->kind == NODE_ACCESS) {
    int foff = 0;
    Type *obj_type = n->access.object ? n->access.object->type : NULL;
    const char *base = NULL;
    int64_t boff = 0;
    Field *field;
    int arrow = n->access.op && n->access.op->spelling &&
                strcmp(n->access.op->spelling, "->") == 0;
    if (arrow || !obj_type || !(obj_type->kind & (TYPE_STRUCT | TYPE_UNION)))
      return -1;
    if (static_lvalue_addr(ctx, n->access.object, &base, &boff) != 0)
      return -1;
    field = lower_find_field(obj_type, n->access.member, &foff);
    if (!field)
      return -1;
    *sym_out = base;
    *off_out = boff + foff;
    return 0;
  }
  if (n->kind == NODE_SUBSCRIPT) {
    Type *lty = n->e.lhs ? n->e.lhs->type : NULL;
    const char *base = NULL;
    int64_t boff = 0, iv = 0;
    Type *elem;
    size_t es;
    if (!lty || !(lty->kind & TYPE_ARRAY))
      return -1;
    if (static_lvalue_addr(ctx, n->e.lhs, &base, &boff) != 0)
      return -1;
    if (eval_const_int(n->e.rhs, &iv) != 0 || iv < 0)
      return -1;
    elem = lty->ty_array.atype;
    es = static_type_size(elem, NULL);
    if (es == 0 && elem)
      es = (size_t)(elem->size > 0 ? elem->size : 1);
    *sym_out = base;
    *off_out = boff + iv * (int64_t)es;
    return 0;
  }
  if (n->kind == NODE_INITIALIZER && n->type) {
    const char *name = NULL;
    if (emit_anon_static(ctx, n->type, n, &name) != 0)
      return -1;
    *sym_out = name;
    *off_out = 0;
    return 0;
  }
  if (n->kind == NODE_STRING) {
    DecodedString decoded;
    const char *name;
    if (literal_decode_string(n->v.value ? n->v.value->spelling : NULL,
                              &decoded) != LITERAL_OK ||
        decoded.wide) {
      literal_decoded_string_free(&decoded);
      return -1;
    }
    name = ir_data_string(ctx->module, (const char *)decoded.data,
                          decoded.units + 1);
    literal_decoded_string_free(&decoded);
    if (!name)
      return -1;
    *sym_out = name;
    *off_out = 0;
    return 0;
  }
  return -1;
}

static int eval_const_double(Node *node, double *out) {
  return const_eval_double(node, NULL,
                           CONST_ALLOW_CASTS | CONST_ALLOW_COMMA |
                               CONST_LC_SHORT | CONST_TERNARY_SHORT |
                               CONST_ALLOW_FLOAT,
                           out, NULL)
             ? 0
             : -1;
}

static int static_write_value(StaticInitCtx *ctx, Type *type, Node *init,
                              size_t offset) {
  if (!ctx || ctx->failed || !type)
    return -1;
  if (!init)
    return 0;
  if (type->kind & TYPE_ARRAY) {
    Type *elem = type->ty_array.atype;
    if (init->kind == NODE_STRING && elem && elem->size == 1 &&
        TYPE_IS_INTEGER(elem)) {
      DecodedString decoded;
      int alen = type->ty_array.length;
      size_t es = static_type_size(elem, NULL);
      size_t total, copy;
      if (es == 0)
        es = 1;
      if (literal_decode_string(init->v.value ? init->v.value->spelling : NULL,
                                &decoded) != LITERAL_OK ||
          decoded.wide) {
        literal_decoded_string_free(&decoded);
        return -1;
      }
      if (alen <= 0)
        alen = (int)decoded.units + 1;
      total = es * (size_t)alen;
      copy = decoded.units < total ? decoded.units : total;
      if (offset + total > ctx->size) {
        literal_decoded_string_free(&decoded);
        return -1;
      }
      if (copy)
        memcpy(ctx->bytes + offset, decoded.data, copy);
      if (total > copy && copy < total)
        ctx->bytes[offset + copy] = 0;
      literal_decoded_string_free(&decoded);
      return 0;
    }
    if (init->kind == NODE_STRING && elem && elem->size == 4 &&
        TYPE_IS_INTEGER(elem) && init->v.value && init->v.value->spelling &&
        init->v.value->spelling[0] == 'L') {
      DecodedString decoded;
      int alen = type->ty_array.length;
      size_t es = static_type_size(elem, NULL);
      size_t total, copy;
      if (es == 0)
        es = 4;
      if (literal_decode_string(init->v.value->spelling, &decoded) !=
              LITERAL_OK ||
          !decoded.wide) {
        literal_decoded_string_free(&decoded);
        return -1;
      }
      if (alen <= 0)
        alen = (int)decoded.units + 1;
      total = es * (size_t)alen;
      copy = (decoded.units + 1) * 4;
      if (copy > total)
        copy = total;
      if (offset + total > ctx->size) {
        literal_decoded_string_free(&decoded);
        return -1;
      }
      if (copy)
        memcpy(ctx->bytes + offset, decoded.data, copy);
      literal_decoded_string_free(&decoded);
      return 0;
    }
    if (init->kind == NODE_INITIALIZER) {
      Node *elt;
      int cursor = 0;
      size_t es = static_type_size(elem, NULL);
      if (es == 0 && elem)
        es = (size_t)(elem->size > 0 ? elem->size : 1);
      for (elt = init->init.elements; elt && !ctx->failed; elt = elt->next) {
        int idx = cursor;
        Node *des = elt->init.designators;
        Node *rest = NULL;
        size_t eoff;
        if (des && des->kind == NODE_SUBSCRIPT) {
          int64_t iv = 0;
          if (eval_const_int(des->e.lhs, &iv) != 0 || iv < 0)
            return -1;
          idx = (int)iv;
          rest = des->next;
        }
        if (type->ty_array.length > 0 && idx >= type->ty_array.length)
          return -1;
        eoff = offset + (size_t)idx * es;
        if (static_write_designator(ctx, elem, elt->init.value, eoff, rest) !=
            0)
          return -1;
        cursor = idx + 1;
      }
      return 0;
    }
    if (init->kind == NODE_INITIALIZER)
      return -1;
    return -1;
  }
  if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
    if (init->kind != NODE_INITIALIZER)
      return -1;
    {
      Node *elt;
      Field *cursor = first_initializable_field(type->ty_comp.fields);
      for (elt = init->init.elements; elt && !ctx->failed; elt = elt->next) {
        Node *des = elt->init.designators;
        Node *value = elt->init.value;
        if (des) {
          if (static_write_designator(ctx, type, value, offset, des) != 0)
            return -1;
        } else {
          Field *f;
          if (!cursor)
            return -1;
          f = cursor;
          if (type->kind & TYPE_UNION) {
            cursor = NULL;
          } else {
            cursor = first_initializable_field(f->next);
          }
          if (f->bitfield.length > 0) {
            if (static_write_bitfield(ctx, f, value,
                                      offset + (size_t)f->offset) != 0)
              return -1;
          } else if (static_write_value(ctx, f->type, value,
                                        offset + (size_t)f->offset) != 0) {
            return -1;
          }
        }
      }
    }
    return 0;
  }
  if (init->kind == NODE_INITIALIZER) {
    Node *elt = init->init.elements;
    while (elt && !elt->init.value)
      elt = elt->next;
    if (!elt)
      return 0;
    return static_write_value(ctx, type, elt->init.value, offset);
  }
  if (TYPE_IS_FLOATING(type)) {
    double d;
    if (eval_const_double(init, &d) != 0)
      return -1;
    if (type->size == 4) {
      float f = (float)d;
      uint32_t u;
      memcpy(&u, &f, sizeof u);
      static_write_le(ctx, offset, 4, (int64_t)u);
    } else if (type->size == 8) {
      uint64_t u;
      memcpy(&u, &d, sizeof u);
      static_write_le(ctx, offset, 8, (int64_t)u);
    } else {
      return -1;
    }
    return 0;
  }
  if (type->kind & TYPE_POINTER) {
    Node *n = init;
    while (n && n->kind == NODE_TYPECAST && n->e.lhs)
      n = n->e.lhs;
    if (!n)
      return -1;
    if (n->kind == NODE_STRING) {
      DecodedString decoded;
      const char *name;
      if (literal_decode_string(n->v.value ? n->v.value->spelling : NULL,
                                &decoded) != LITERAL_OK ||
          decoded.wide) {
        literal_decoded_string_free(&decoded);
        return -1;
      }
      name = ir_data_string(ctx->module, (const char *)decoded.data,
                            decoded.units + 1);
      literal_decoded_string_free(&decoded);
      if (!name)
        return -1;
      static_patch_add(ctx, offset, name, 0);
      return 0;
    }
    if (n->kind == NODE_BINARY && n->sem_op && n->e.lhs && n->e.rhs &&
        (!strcmp(n->sem_op, "add") || !strcmp(n->sem_op, "sub"))) {
      Node *base = n->e.lhs;
      Node *index = n->e.rhs;
      int64_t iv = 0;
      if (!(base->type && (base->type->kind & (TYPE_POINTER | TYPE_ARRAY))) ||
          eval_const_int(index, &iv) != 0)
        return -1;
      {
        const char *sym = NULL;
        int64_t off = 0;
        int es = pointer_elem_size(base->type);
        if (static_lvalue_addr(ctx, base, &sym, &off) != 0)
          return -1;
        if (!strcmp(n->sem_op, "sub"))
          iv = -iv;
        static_patch_add(ctx, offset, sym, off + iv * (int64_t)es);
        return 0;
      }
    }
    if (n->kind == NODE_UNARY && n->sem_op && strcmp(n->sem_op, "addr") == 0) {
      const char *sym = NULL;
      int64_t off = 0;
      if (static_lvalue_addr(ctx, n->e.lhs, &sym, &off) != 0)
        return -1;
      static_patch_add(ctx, offset, sym, off);
      return 0;
    }
    if (n->kind == NODE_IDENT && n->symbol &&
        (n->symbol->kind == SYMBOL_FUNCTION ||
         (n->type && (n->type->kind & TYPE_ARRAY)))) {
      if (!n->symbol->ident || !n->symbol->ident->spelling)
        return -1;
      static_patch_add(ctx, offset, n->symbol->ident->spelling, 0);
      return 0;
    }
    if (n->kind == NODE_INITIALIZER && n->type) {
      const char *name = NULL;
      if (emit_anon_static(ctx, n->type, n, &name) != 0)
        return -1;
      static_patch_add(ctx, offset, name, 0);
      return 0;
    }
    {
      int64_t v = 0;
      if (eval_const_int(n, &v) == 0) {
        static_write_le(ctx, offset, 8, v);
        return 0;
      }
    }
    return -1;
  }
  if (TYPE_IS_INTEGER(type) || (type->kind & TYPE_ENUM)) {
    int64_t v = 0;
    if (eval_const_int(init, &v) != 0)
      return -1;
    static_write_le(ctx, offset,
                    type->size > 0 && type->size <= 8 ? type->size : 4, v);
    return 0;
  }
  return -1;
}

static int emit_static_data_object(StaticInitCtx *parent, const char *name,
                                   Type *type, Node *init) {
  StaticInitCtx ctx;
  size_t size;
  int align;
  if (!parent || !parent->module || !name || !type)
    return -1;
  size = static_type_size(type, init);
  if (size == 0)
    size = 1;
  memset(&ctx, 0, sizeof ctx);
  ctx.module = parent->module;
  ctx.size = size;
  ctx.bytes = (unsigned char *)calloc(1, size);
  ctx.anon_counter = parent->anon_counter;
  if (!ctx.bytes)
    return -1;
  if (static_write_value(&ctx, type, init, 0) != 0 || ctx.failed) {
    static_init_clear(&ctx);
    free(ctx.bytes);
    return -1;
  }
  align = type->align > 0 ? type->align : 1;
  if (align > 16)
    align = 16;
  if (ir_data_blob(ctx.module, name, align, (const char *)ctx.bytes, size) !=
      0) {
    static_init_clear(&ctx);
    free(ctx.bytes);
    return -1;
  }
  for (DataPatchLocal *patch = ctx.patches; patch; patch = patch->next) {
    if (ir_data_patch(ctx.module, name, patch->offset, patch->symbol,
                      patch->addend) != 0)
      ctx.failed = 1;
  }
  static_init_clear(&ctx);
  free(ctx.bytes);
  return ctx.failed ? -1 : 0;
}

static int emit_static_object_for(IrModule *m, const char *name, Type *type,
                                  Node *init) {
  StaticInitCtx ctx;
  size_t counter = 0;
  memset(&ctx, 0, sizeof ctx);
  ctx.module = m;
  ctx.anon_counter = &counter;
  return emit_static_data_object(&ctx, name, type, init);
}

static int emit_anon_static(StaticInitCtx *ctx, Type *type, Node *init,
                            const char **sym_out) {
  char name[64];
  for (;;) {
    snprintf(name, sizeof name, ".cl%zu", (*ctx->anon_counter)++);
    if (!ir_data_lookup(ctx->module, name))
      break;
  }
  if (emit_static_data_object(ctx, name, type, init) != 0)
    return -1;
  *sym_out = ir_data_lookup(ctx->module, name);
  return *sym_out ? 0 : -1;
}

typedef struct GlobalEnt {
  Symbol *symbol;
  Type *type;
  Node *init;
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

  /* Qualifiers are not retained on individual LLIR memory operations.
   * Conservatively disable widening across the unit when they occur. */
  if (unit->lexer) {
    for (size_t i = 0; i < unit->lexer->pp_count; i++) {
      const char *s = unit->lexer->pp_tokens[i]->spelling;
      if (s && (!strcmp(s, "volatile") || !strcmp(s, "_Atomic") ||
                !strncmp(s, "__qcc_atomic_", 13))) {
        ir_set_ordered_memory(l.module, 1);
        break;
      }
    }
  }

  /* Collect file-scope objects before lowering functions so every
     identifier can refer to the data definition. */
  for (n = unit->tree->decl.body; n && !l.failed; n = n->next) {
    GlobalEnt *g = NULL;
    if (n->kind != NODE_OBJECT)
      continue;
    if ((n->storage_class & 3) == 3)
      continue;
    if ((n->storage_class & 3) == 2 && !n->decl.init)
      continue;
    if (!n->symbol || n->symbol->kind != SYMBOL_OBJECT || !n->symbol->ident ||
        !n->symbol->ident->spelling || !n->type) {
      fail_at(&l, n, "unsupported global declaration in IR lowering");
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
        GlobalEnt *grown = (GlobalEnt *)realloc(globals, cap * sizeof *grown);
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
      g->init = NULL;
    } else if (g->type->size == 0 && n->type->size > 0) {
      g->type = n->type;
    }
    if (n->decl.init)
      g->init = n->decl.init;
    if (n->symbol->duration == SYMBOL_DURATION_STATIC && !g->init &&
        globals == NULL) { /* unreachable, keeps structure explicit */
    }
  }
  for (size_t k = 0; k < global_count && !l.failed; k++) {
    StaticInitCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.module = l.module;
    ctx.anon_counter = &l.anon_counter;
    if (emit_static_data_object(&ctx, globals[k].symbol->ident->spelling,
                                globals[k].type, globals[k].init) != 0) {
      fail_at(&l, NULL, "cannot define global variable in IR lowering");
      break;
    }
    if (globals[k].symbol->is_thread_local &&
        ir_data_thread_local(l.module, globals[k].symbol->ident->spelling) !=
            0) {
      fail_at(&l, NULL, "cannot mark global variable thread-local");
      break;
    }
    if (globals[k].symbol->linkage != SYMBOL_LINKAGE_INTERNAL &&
        ir_data_export(l.module, globals[k].symbol->ident->spelling) != 0) {
      fail_at(&l, NULL, "cannot export global variable in IR lowering");
      break;
    }
  }
  free(globals);

  for (n = unit->tree->decl.body; n && !l.failed; n = n->next) {
    switch (n->kind) {
    case NODE_FUNCTION:
      if (lower_function(&l, n) != 0 && !l.failed)
        fail_at(&l, n, "cannot lower function in IR lowering");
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
    lower_state_clear(&l);
    ir_module_destroy(l.module);
    return 1;
  }
  if (ir_materialize_phi_globals(l.module) != 0) {
    ir_module_destroy(l.module);
    return 1;
  }
  *out = l.module;
  return 0;
}
