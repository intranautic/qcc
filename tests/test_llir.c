#include "qcc/llir.h"
#include <assert.h>

int main(void) {
  char name[] = "choose";
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, name, IR_W);
  IrBlock *entry = ir_block(f, "entry"), *yes = ir_block(f, "yes");
  IrBlock *no = ir_block(f, "no");
  IrValue x = ir_temp(f, IR_W);
  IrFunction *g = ir_function(m, "address", IR_PTR);
  IrBlock *addr = ir_block(g, "entry");
  IrValue p = ir_temp(g, IR_PTR);
  name[0] = 'X';
  assert(ir_append(entry, IR_ADD, x, ir_imm(IR_W, 40), ir_imm(IR_W, 2)) == 0);
  assert(ir_jnz(entry, x, yes, no) == 0);
  assert(ir_ret(yes, x) == 0);
  assert(ir_jmp(no, yes) == 0);
  assert(ir_append(addr, IR_COPY, p, ir_imm(IR_PTR, 0), ir_none()) == 0);
  assert(ir_ret(addr, p) == 0);
  assert(ir_dump(m, stdout) == 0);
  ir_module_destroy(m);

  m = ir_module_new();
  f = ir_function(m, "partial", IR_VOID);
  entry = ir_block(f, "entry");
  yes = ir_block(ir_function(m, "other", IR_VOID), "entry");
  assert(ir_dump(m, stdout) < 0);
  assert(ir_jmp(entry, yes) < 0);
  assert(ir_ret(entry, ir_imm(IR_VOID, 0)) < 0);
  assert(ir_ret(entry, ir_temp(f, IR_VOID)) < 0);
  assert(ir_ret(entry, ir_none()) == 0);
  assert(ir_ret(entry, ir_none()) < 0);
  ir_module_destroy(m);
  return 0;
}
