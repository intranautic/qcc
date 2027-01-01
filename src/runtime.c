#include "qcc/runtime.h"

#include <string.h>

/* Non-zero per-object canary.  Deliberately constant: the canary is a
 * placeholder until the stack-protector wires up a real random cookie
 * (TLS/__security_cookie); the backend's ELF64 TLS support already covers
 * what that needs. */
#define QCC_STACK_CANARY ((int64_t)0x9e3779b97f4a7c15ULL)

static int module_has_function(const IrModule *module, const char *name) {
  IR_FOREACH_FUNCTION(module, f) {
    if (f->name && strcmp(f->name, name) == 0)
      return 1;
  }
  return 0;
}

static int module_calls(const IrModule *module, const char *name) {
  IR_FOREACH_FUNCTION(module, f) {
    IR_FOREACH_BLOCK(f, b) {
      IR_FOREACH_INST(b, i) {
        if (i->op == IR_CALL && !i->indirect && i->callee &&
            strcmp(i->callee, name) == 0)
          return 1;
      }
    }
  }
  return 0;
}

static int add_guard_init(IrModule *m) {
  IrFunction *f = ir_function(m, "__qcc_stack_chk_guard_init", IR_VOID);
  IrValue slot;
  if (!f || ir_set_export(f, 0) != 0 ||
      ir_param(f, "slot", IR_PTR, &slot) != 0)
    return -1;
  IrBlock *b = ir_block(f, "entry");
  if (!b || ir_store(b, ir_imm(IR_L, QCC_STACK_CANARY), slot) != 0 ||
      ir_ret(b, ir_none()) != 0)
    return -1;
  return 0;
}

static int add_guard(IrModule *m) {
  IrFunction *f = ir_function(m, "__qcc_stack_chk_guard", IR_L);
  IrBlock *b = f && ir_set_export(f, 0) == 0 ? ir_block(f, "entry") : NULL;
  if (!b || ir_ret(b, ir_imm(IR_L, QCC_STACK_CANARY)) != 0)
    return -1;
  return 0;
}

static int add_fail(IrModule *m) {
  IrFunction *f = ir_function(m, "__stack_chk_fail", IR_VOID);
  IrBlock *b = f && ir_set_export(f, 0) == 0 ? ir_block(f, "entry") : NULL;
  if (!b || ir_call(b, ir_none(), "abort", 0, NULL) != 0 ||
      ir_ret(b, ir_none()) != 0)
    return -1;
  return 0;
}

int runtime_add_helpers(IrModule *module) {
  static const struct {
    const char *name;
    int (*add)(IrModule *);
  } helpers[] = {
      {"__qcc_stack_chk_guard_init", add_guard_init},
      {"__qcc_stack_chk_guard", add_guard},
      {"__stack_chk_fail", add_fail},
  };
  for (size_t i = 0; i < sizeof helpers / sizeof helpers[0]; i++) {
    if (!module_calls(module, helpers[i].name) ||
        module_has_function(module, helpers[i].name))
      continue;
    if (helpers[i].add(module) != 0)
      return -1;
  }
  return 0;
}
