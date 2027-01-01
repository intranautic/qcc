#include "qcc/x86_abi.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BIT(reg) (UINT32_C(1) << (reg))

static void test_info_and_types(void) {
  const X86AbiInfo *sysv = x86_abi_info(X86_ABI_SYSV);
  const X86AbiInfo *win64 = x86_abi_info(X86_ABI_WIN64);
  X86AbiClass cls;

  assert(x86_abi_info(X86_ABI_INVALID) == NULL);
  assert(x86_abi_info((X86Abi)99) == NULL);
  assert(strcmp(x86_abi_name(X86_ABI_SYSV), "sysv-amd64") == 0);
  assert(strcmp(x86_abi_name(X86_ABI_WIN64), "win64") == 0);
  assert(strcmp(x86_abi_name(X86_ABI_INVALID), "invalid") == 0);

  assert(sysv && win64);
  assert(sysv->gp_arg_count == 6);
  assert(sysv->gp_arg_regs[0] == 7 && sysv->gp_arg_regs[1] == 6);
  assert(sysv->gp_arg_regs[2] == 2 && sysv->gp_arg_regs[3] == 1);
  assert(sysv->gp_arg_regs[4] == 8 && sysv->gp_arg_regs[5] == 9);
  assert(sysv->xmm_arg_count == 8);
  assert(sysv->xmm_arg_regs[0] == 0 && sysv->xmm_arg_regs[7] == 7);
  assert(sysv->gp_return_reg == 0 && sysv->xmm_return_reg == 0);
  assert(sysv->shadow_space_bytes == 0 && sysv->stack_arg_offset == 0);

  assert(win64->gp_arg_count == 4);
  assert(win64->gp_arg_regs[0] == 1 && win64->gp_arg_regs[1] == 2);
  assert(win64->gp_arg_regs[2] == 8 && win64->gp_arg_regs[3] == 9);
  assert(win64->xmm_arg_count == 4);
  assert(win64->xmm_arg_regs[0] == 0 && win64->xmm_arg_regs[3] == 3);
  assert(win64->gp_return_reg == 0 && win64->xmm_return_reg == 0);
  assert(win64->shadow_space_bytes == 32);
  assert(win64->stack_arg_offset == 32);

  assert(strcmp(x86_gpr_name(0), "rax") == 0);
  assert(strcmp(x86_gpr_name(1), "rcx") == 0);
  assert(strcmp(x86_gpr_name(7), "rdi") == 0);
  assert(strcmp(x86_gpr_name(15), "r15") == 0);
  assert(x86_gpr_name(16) == NULL);
  assert(strcmp(x86_xmm_name(0), "xmm0") == 0);
  assert(strcmp(x86_xmm_name(15), "xmm15") == 0);
  assert(x86_xmm_name(16) == NULL);

  assert(x86_abi_classify_type(IR_W, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_INT);
  assert(x86_abi_classify_type(IR_L, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_INT);
  assert(x86_abi_classify_type(IR_PTR, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_INT);
  assert(x86_abi_classify_type(IR_S, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_FP);
  assert(x86_abi_classify_type(IR_D, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_FP);
  assert(x86_abi_classify_type(IR_VOID, &cls) == X86_OK &&
         cls == X86_ABI_CLASS_NONE);
  assert(x86_abi_classify_type(IR_INVALID, &cls) == X86_ERR_INVALID_TYPE);
  assert(x86_abi_classify_type((IrType)99, &cls) == X86_ERR_INVALID_TYPE);
  assert(x86_abi_classify_type(IR_W, NULL) == X86_ERR_INVALID_ARG);
}

static void test_sysv_mixed_args(void) {
  const IrType args[] = {
      IR_W,  IR_D, IR_L, IR_S, IR_PTR, IR_D, /* 0..5 */
      IR_W,  IR_S, IR_W, IR_D, IR_D,   IR_W, /* 6..11 */
      IR_S,  IR_D, IR_D, IR_W, IR_S,   IR_D, /* 12..17 */
  };
  X86CallPlan plan;
  char diag[128];
  size_t i;

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_D, args,
                           sizeof args / sizeof args[0], 0, 0, &plan, diag,
                           sizeof diag) == X86_OK);
  assert(diag[0] == '\0');
  assert(plan.nargs == 18);
  assert(plan.ret.kind == X86_LOC_XMM && plan.ret.reg == 0 &&
         plan.ret.cls == X86_ABI_CLASS_FP);

  assert(plan.args[0].kind == X86_LOC_GPR && plan.args[0].reg == 7);
  assert(plan.args[1].kind == X86_LOC_XMM && plan.args[1].reg == 0);
  assert(plan.args[2].kind == X86_LOC_GPR && plan.args[2].reg == 6);
  assert(plan.args[3].kind == X86_LOC_XMM && plan.args[3].reg == 1);
  assert(plan.args[4].kind == X86_LOC_GPR && plan.args[4].reg == 2);
  assert(plan.args[5].kind == X86_LOC_XMM && plan.args[5].reg == 2);
  assert(plan.args[6].kind == X86_LOC_GPR && plan.args[6].reg == 1);
  assert(plan.args[7].kind == X86_LOC_XMM && plan.args[7].reg == 3);
  assert(plan.args[8].kind == X86_LOC_GPR && plan.args[8].reg == 8);
  assert(plan.args[9].kind == X86_LOC_XMM && plan.args[9].reg == 4);
  assert(plan.args[10].kind == X86_LOC_XMM && plan.args[10].reg == 5);
  assert(plan.args[11].kind == X86_LOC_GPR && plan.args[11].reg == 9);
  assert(plan.args[12].kind == X86_LOC_XMM && plan.args[12].reg == 6);
  assert(plan.args[13].kind == X86_LOC_XMM && plan.args[13].reg == 7);

  for (i = 14; i < 18; i++) {
    assert(plan.args[i].kind == X86_LOC_STACK);
    assert(plan.args[i].home_offset == -1);
    assert(plan.args[i].stack_slot == i - 14);
    assert(plan.args[i].stack_offset == (int64_t)((i - 14) * 8));
    assert(plan.args[i].dup_kind == X86_LOC_NONE);
  }
  assert(plan.args[14].cls == X86_ABI_CLASS_FP);
  assert(plan.args[15].cls == X86_ABI_CLASS_INT);
  assert(plan.args[16].cls == X86_ABI_CLASS_FP);
  assert(plan.args[17].cls == X86_ABI_CLASS_FP);
  assert(plan.gp_regs_used == 6);
  assert(plan.xmm_regs_used == 8);
  assert(plan.stack_arg_count == 4);
  assert(plan.stack_arg_bytes == 32);
  assert(plan.shadow_space_bytes == 0);
  assert(plan.outgoing_arg_bytes == 32);
  assert(plan.var.al == 8);
  assert(plan.var.al_required == 0);
  assert(plan.var.register_save_area_bytes == 0);
}

static void test_sysv_independent_class_overflow(void) {
  /* Seven integers exhaust GPRs; the double still gets XMM0. */
  const IrType int_heavy[] = {IR_W, IR_W, IR_W, IR_W, IR_W,
                              IR_W, IR_W, IR_D};
  /* Nine doubles exhaust XMMs; the integer still gets RDI. */
  const IrType fp_heavy[] = {IR_D, IR_D, IR_D, IR_D, IR_D,
                             IR_D, IR_D, IR_D, IR_D, IR_PTR};
  X86CallPlan plan;

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_VOID, int_heavy,
                           sizeof int_heavy / sizeof int_heavy[0], 0, 0,
                           &plan, NULL, 0) == X86_OK);
  assert(plan.ret.kind == X86_LOC_NONE && plan.ret.cls == X86_ABI_CLASS_NONE);
  assert(plan.args[6].kind == X86_LOC_STACK);
  assert(plan.args[6].stack_offset == 0 && plan.args[6].stack_slot == 0);
  assert(plan.args[7].kind == X86_LOC_XMM && plan.args[7].reg == 0);
  assert(plan.gp_regs_used == 6 && plan.xmm_regs_used == 1);
  assert(plan.stack_arg_count == 1 && plan.stack_arg_bytes == 8);

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_VOID, fp_heavy,
                           sizeof fp_heavy / sizeof fp_heavy[0], 0, 0,
                           &plan, NULL, 0) == X86_OK);
  assert(plan.args[8].kind == X86_LOC_STACK);
  assert(plan.args[8].stack_offset == 0 && plan.args[8].stack_slot == 0);
  assert(plan.args[9].kind == X86_LOC_GPR && plan.args[9].reg == 7);
  assert(plan.gp_regs_used == 1 && plan.xmm_regs_used == 8);
  assert(plan.stack_arg_count == 1 && plan.stack_arg_bytes == 8);
}

static void test_win64_positional_args(void) {
  const IrType mixed[] = {IR_W, IR_D, IR_PTR, IR_S, IR_L, IR_D, IR_W};
  const IrType five_fp[] = {IR_D, IR_D, IR_D, IR_D, IR_D};
  X86CallPlan plan;

  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_L, mixed,
                           sizeof mixed / sizeof mixed[0], 0, 0, &plan, NULL,
                           0) == X86_OK);
  /* Position 0: integer rcx.  Position 1: FP xmm1 (not xmm0). */
  assert(plan.args[0].kind == X86_LOC_GPR && plan.args[0].reg == 1);
  assert(plan.args[0].home_offset == 0);
  assert(plan.args[1].kind == X86_LOC_XMM && plan.args[1].reg == 1);
  assert(plan.args[1].home_offset == 8);
  /* Position 2: integer r8 (not rdx).  Position 3: FP xmm3 (not xmm2). */
  assert(plan.args[2].kind == X86_LOC_GPR && plan.args[2].reg == 8);
  assert(plan.args[2].home_offset == 16);
  assert(plan.args[3].kind == X86_LOC_XMM && plan.args[3].reg == 3);
  assert(plan.args[3].home_offset == 24);
  /* Positions 4+: stack, starting after the 32-byte shadow space. */
  assert(plan.args[4].kind == X86_LOC_STACK &&
         plan.args[4].stack_slot == 0 && plan.args[4].stack_offset == 32);
  assert(plan.args[5].kind == X86_LOC_STACK &&
         plan.args[5].stack_slot == 1 && plan.args[5].stack_offset == 40);
  assert(plan.args[6].kind == X86_LOC_STACK &&
         plan.args[6].stack_slot == 2 && plan.args[6].stack_offset == 48);
  assert(plan.args[4].home_offset == -1 && plan.args[5].home_offset == -1);
  assert(plan.args[0].dup_kind == X86_LOC_NONE);
  assert(plan.args[1].dup_kind == X86_LOC_NONE);
  assert(plan.gp_regs_used == 2 && plan.xmm_regs_used == 2);
  assert(plan.stack_arg_count == 3 && plan.stack_arg_bytes == 24);
  assert(plan.shadow_space_bytes == 32);
  assert(plan.outgoing_arg_bytes == 56);
  assert(plan.ret.kind == X86_LOC_GPR && plan.ret.reg == 0);

  /* Positional rule: the fifth double goes on the stack, not XMM4. */
  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_D, five_fp,
                           sizeof five_fp / sizeof five_fp[0], 0, 0, &plan,
                           NULL, 0) == X86_OK);
  assert(plan.args[0].kind == X86_LOC_XMM && plan.args[0].reg == 0);
  assert(plan.args[1].kind == X86_LOC_XMM && plan.args[1].reg == 1);
  assert(plan.args[2].kind == X86_LOC_XMM && plan.args[2].reg == 2);
  assert(plan.args[3].kind == X86_LOC_XMM && plan.args[3].reg == 3);
  assert(plan.args[4].kind == X86_LOC_STACK &&
         plan.args[4].stack_offset == 32 && plan.args[4].home_offset == -1);
  assert(plan.xmm_regs_used == 4 && plan.gp_regs_used == 0);
  assert(plan.stack_arg_count == 1 && plan.outgoing_arg_bytes == 40);
}

static void test_returns_and_void(void) {
  const IrType one_w[] = {IR_W};
  X86CallPlan plan;

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, NULL, 0, 0, 0, &plan, NULL,
                           0) == X86_OK);
  assert(plan.ret.kind == X86_LOC_GPR && plan.ret.reg == 0 &&
         plan.ret.cls == X86_ABI_CLASS_INT && plan.ret.type == IR_W);
  assert(plan.gp_regs_used == 0 && plan.xmm_regs_used == 0);

  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_PTR, NULL, 0, 0, 0, &plan, NULL,
                           0) == X86_OK);
  assert(plan.ret.kind == X86_LOC_GPR && plan.ret.reg == 0 &&
         plan.ret.cls == X86_ABI_CLASS_INT);

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_S, one_w, 1, 0, 0, &plan, NULL,
                           0) == X86_OK);
  assert(plan.ret.kind == X86_LOC_XMM && plan.ret.reg == 0 &&
         plan.ret.type == IR_S);
  assert(plan.args[0].kind == X86_LOC_GPR && plan.args[0].reg == 7);

  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_VOID, NULL, 0, 0, 0, &plan, NULL,
                           0) == X86_OK);
  assert(plan.ret.kind == X86_LOC_NONE && plan.ret.cls == X86_ABI_CLASS_NONE &&
         plan.ret.reg == 0);
}

static void test_sysv_variadic(void) {
  const IrType args[] = {IR_PTR, IR_D, IR_W, IR_S, IR_D};
  const IrType ten_fp[] = {IR_D, IR_D, IR_D, IR_D, IR_D,
                           IR_D, IR_D, IR_D, IR_D, IR_D};
  X86CallPlan plan;

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, args,
                           sizeof args / sizeof args[0], 1, 1, &plan, NULL,
                           0) == X86_OK);
  assert(plan.var.is_variadic == 1);
  assert(plan.var.named_args == 1);
  assert(plan.var.xmm_reg_count == 3);
  assert(plan.var.al == 3);
  assert(plan.var.al_required == 1);
  assert(plan.var.fp_duplicated_in_gpr == 0);
  assert(plan.var.shadow_space_bytes == 0);
  assert(plan.var.register_save_area_bytes == 176);
  assert(plan.var.register_save_area_align == 16);
  assert(plan.args[0].kind == X86_LOC_GPR && plan.args[0].reg == 7);

  /* AL saturates at 8 when more than eight FP args overflow to the stack. */
  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, ten_fp,
                           sizeof ten_fp / sizeof ten_fp[0], 1, 1, &plan,
                           NULL, 0) == X86_OK);
  assert(plan.var.xmm_reg_count == 8);
  assert(plan.var.al == 8);
  assert(plan.var.al_required == 1);
  assert(plan.args[8].kind == X86_LOC_STACK &&
         plan.args[8].stack_offset == 0);
  assert(plan.args[9].kind == X86_LOC_STACK &&
         plan.args[9].stack_offset == 8);
  assert(plan.stack_arg_bytes == 16);

  /* Non-variadic call reports XMM count but requires neither AL nor area. */
  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, args,
                           sizeof args / sizeof args[0], 0, 0, &plan, NULL,
                           0) == X86_OK);
  assert(plan.var.is_variadic == 0);
  assert(plan.var.xmm_reg_count == 3 && plan.var.al == 3);
  assert(plan.var.al_required == 0);
  assert(plan.var.register_save_area_bytes == 0);
}

static void test_win64_variadic(void) {
  const IrType args[] = {IR_D, IR_W, IR_S, IR_D, IR_D};
  const IrType fp_only[] = {IR_D, IR_D};
  X86CallPlan plan;

  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_W, args,
                           sizeof args / sizeof args[0], 1, 1, &plan, NULL,
                           0) == X86_OK);
  assert(plan.var.is_variadic == 1);
  assert(plan.var.named_args == 1);
  assert(plan.var.xmm_reg_count == 3);
  assert(plan.var.al == 0 && plan.var.al_required == 0);
  assert(plan.var.fp_duplicated_in_gpr == 1);
  assert(plan.var.shadow_space_bytes == 32);
  assert(plan.var.register_save_area_bytes == 32);
  assert(plan.var.register_save_area_align == 8);

  /* FP args in positions 0..3 also go into the positional GPR. */
  assert(plan.args[0].kind == X86_LOC_XMM && plan.args[0].reg == 0);
  assert(plan.args[0].dup_kind == X86_LOC_GPR && plan.args[0].dup_reg == 1);
  assert(plan.args[0].home_offset == 0);
  assert(plan.args[1].kind == X86_LOC_GPR && plan.args[1].reg == 2);
  assert(plan.args[1].dup_kind == X86_LOC_NONE);
  assert(plan.args[1].home_offset == 8);
  assert(plan.args[2].kind == X86_LOC_XMM && plan.args[2].reg == 2);
  assert(plan.args[2].dup_kind == X86_LOC_GPR && plan.args[2].dup_reg == 8);
  assert(plan.args[2].home_offset == 16);
  assert(plan.args[3].kind == X86_LOC_XMM && plan.args[3].reg == 3);
  assert(plan.args[3].dup_kind == X86_LOC_GPR && plan.args[3].dup_reg == 9);
  assert(plan.args[3].home_offset == 24);
  /* Position 4 is on the stack and has no GPR duplicate. */
  assert(plan.args[4].kind == X86_LOC_STACK &&
         plan.args[4].stack_offset == 32);
  assert(plan.args[4].dup_kind == X86_LOC_NONE);
  assert(plan.gp_regs_used == 4);
  assert(plan.xmm_regs_used == 3);
  assert(plan.stack_arg_bytes == 8 && plan.outgoing_arg_bytes == 40);

  /* Non-variadic FP arguments are not duplicated into GPRs. */
  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_VOID, fp_only, 2, 0, 0, &plan,
                           NULL, 0) == X86_OK);
  assert(plan.var.fp_duplicated_in_gpr == 0);
  assert(plan.args[0].kind == X86_LOC_XMM && plan.args[0].reg == 0);
  assert(plan.args[0].dup_kind == X86_LOC_NONE);
  assert(plan.args[1].kind == X86_LOC_XMM && plan.args[1].reg == 1);
  assert(plan.args[1].dup_kind == X86_LOC_NONE);
  assert(plan.gp_regs_used == 0 && plan.xmm_regs_used == 2);
  assert(plan.var.shadow_space_bytes == 32);
  assert(plan.var.register_save_area_bytes == 32);
}

static void test_register_masks(void) {
  uint32_t sysv_callee_gpr =
      BIT(3) | BIT(5) | BIT(12) | BIT(13) | BIT(14) | BIT(15);
  uint32_t sysv_caller_gpr =
      BIT(0) | BIT(1) | BIT(2) | BIT(6) | BIT(7) | BIT(8) | BIT(9) | BIT(10) |
      BIT(11);
  uint32_t win64_callee_gpr =
      BIT(3) | BIT(5) | BIT(6) | BIT(7) | BIT(12) | BIT(13) | BIT(14) | BIT(15);
  uint32_t win64_caller_gpr =
      BIT(0) | BIT(1) | BIT(2) | BIT(8) | BIT(9) | BIT(10) | BIT(11);

  assert(x86_abi_callee_saved_gpr_mask(X86_ABI_SYSV) == sysv_callee_gpr);
  assert(x86_abi_caller_saved_gpr_mask(X86_ABI_SYSV) == sysv_caller_gpr);
  assert((sysv_callee_gpr & sysv_caller_gpr) == 0);
  assert((sysv_callee_gpr & BIT(4)) == 0 && (sysv_caller_gpr & BIT(4)) == 0);
  assert(x86_abi_callee_saved_xmm_mask(X86_ABI_SYSV) == 0);
  assert(x86_abi_caller_saved_xmm_mask(X86_ABI_SYSV) == 0xFFFFu);

  assert(x86_abi_callee_saved_gpr_mask(X86_ABI_WIN64) == win64_callee_gpr);
  assert(x86_abi_caller_saved_gpr_mask(X86_ABI_WIN64) == win64_caller_gpr);
  assert((win64_callee_gpr & win64_caller_gpr) == 0);
  assert((win64_callee_gpr & BIT(4)) == 0 && (win64_caller_gpr & BIT(4)) == 0);
  assert(x86_abi_callee_saved_xmm_mask(X86_ABI_WIN64) == 0xFFC0u);
  assert(x86_abi_caller_saved_xmm_mask(X86_ABI_WIN64) == 0x003Fu);

  assert(x86_abi_callee_saved_gpr_mask(X86_ABI_INVALID) == 0);
  assert(x86_abi_caller_saved_gpr_mask(X86_ABI_INVALID) == 0);
  assert(x86_abi_callee_saved_xmm_mask(X86_ABI_INVALID) == 0);
  assert(x86_abi_caller_saved_xmm_mask(X86_ABI_INVALID) == 0);
}

static void test_sysv_frames(void) {
  X86FrameLayout frame;
  int64_t rbp_offset;
  char diag[128];

  /* Odd/even local sizes align up to 16. */
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 0, 0, 0, &frame, diag,
                              sizeof diag) == X86_OK);
  assert(diag[0] == '\0');
  assert(frame.local_natural_bytes == 0 && frame.local_aligned_bytes == 0);
  assert(frame.frame_size == 0 && frame.local_offset == 0);
  assert(frame.outgoing_offset == 0 && frame.saved_xmm_offset == 0 &&
         frame.saved_gpr_offset == 0);
  assert(frame.saved_gpr_offsets[3] == -1 && frame.saved_xmm_offsets[0] == -1);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 1, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 8 && frame.local_aligned_bytes == 16);
  assert(frame.local_offset == 0 && frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 8, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 8 && frame.local_aligned_bytes == 16);
  assert(frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 9, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 16 && frame.local_aligned_bytes == 16);
  assert(frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 16, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 16 && frame.local_aligned_bytes == 16);
  assert(frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 17, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 24 && frame.local_aligned_bytes == 32);
  assert(frame.frame_size == 32);

  /* Stack arguments occupy the outgoing area at RSP; odd stack bytes round
   * up to an 8-byte slot, then the outgoing area aligns to 16. */
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 8, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.stack_arg_bytes == 8);
  assert(frame.outgoing_shadow_bytes == 0);
  assert(frame.outgoing_natural_bytes == 8);
  assert(frame.outgoing_aligned_bytes == 16);
  assert(frame.local_offset == 16 && frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 9, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.stack_arg_bytes == 16);
  assert(frame.outgoing_natural_bytes == 16);
  assert(frame.outgoing_aligned_bytes == 16);
  assert(frame.local_offset == 16 && frame.frame_size == 16);

  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 17, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.stack_arg_bytes == 24);
  assert(frame.outgoing_natural_bytes == 24);
  assert(frame.outgoing_aligned_bytes == 32);
  assert(frame.local_offset == 32 && frame.frame_size == 32);

  /* Saved GPRs: rbx (3), rbp (5), r12 (12) in ascending register order. */
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 5, 8,
                              BIT(3) | BIT(5) | BIT(12), 0, &frame, NULL,
                              0) == X86_OK);
  assert(frame.local_natural_bytes == 8 && frame.local_aligned_bytes == 16);
  assert(frame.saved_gpr_slots == 3 && frame.saved_xmm_slots == 0);
  assert(frame.saved_xmm_offset == 16 && frame.saved_gpr_offset == 16);
  assert(frame.saved_gpr_bytes == 24 && frame.saved_xmm_bytes == 0);
  assert(frame.local_offset == 48 && frame.frame_size == 64);
  assert(frame.saved_gpr_offsets[3] == 16);
  assert(frame.saved_gpr_offsets[5] == 24);
  assert(frame.saved_gpr_offsets[12] == 32);
  assert(frame.saved_gpr_offsets[0] == -1);
  assert(frame.saved_gpr_offsets[15] == -1);
  assert(frame.saved_gpr_offsets[12] + 8 <= (int64_t)frame.local_offset);
  assert(frame.local_offset + frame.local_aligned_bytes == frame.frame_size);

  assert(x86_abi_frame_rbp_offset(&frame, 0, &rbp_offset) == X86_OK);
  assert(rbp_offset == -64);
  assert(x86_abi_frame_rbp_offset(&frame, 16, &rbp_offset) == X86_OK);
  assert(rbp_offset == -48);
  assert(x86_abi_frame_rbp_offset(&frame, 48, &rbp_offset) == X86_OK);
  assert(rbp_offset == -16);
  assert(x86_abi_frame_rbp_offset(&frame, 65, &rbp_offset) ==
         X86_ERR_INVALID_ARG);
  assert(x86_abi_frame_rbp_offset(NULL, 0, &rbp_offset) ==
         X86_ERR_INVALID_ARG);
  assert(x86_abi_frame_rbp_offset(&frame, 0, NULL) == X86_ERR_INVALID_ARG);
}

static void test_win64_frames(void) {
  X86FrameLayout frame;

  /* Win64 always reserves the 32-byte shadow/outgoing area at RSP. */
  assert(x86_abi_frame_layout(X86_ABI_WIN64, 0, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.outgoing_shadow_bytes == 32);
  assert(frame.outgoing_natural_bytes == 32);
  assert(frame.outgoing_aligned_bytes == 32);
  assert(frame.local_offset == 32 && frame.frame_size == 32);

  assert(x86_abi_frame_layout(X86_ABI_WIN64, 1, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 8 && frame.local_aligned_bytes == 16);
  assert(frame.local_offset == 32 && frame.frame_size == 48);

  assert(x86_abi_frame_layout(X86_ABI_WIN64, 16, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 16 && frame.local_aligned_bytes == 16);
  assert(frame.local_offset == 32 && frame.frame_size == 48);

  assert(x86_abi_frame_layout(X86_ABI_WIN64, 17, 0, 0, 0, &frame, NULL, 0) ==
         X86_OK);
  assert(frame.local_natural_bytes == 24 && frame.local_aligned_bytes == 32);
  assert(frame.frame_size == 64);

  /* Local bytes, outgoing stack args, saved XMM and saved GPR together. */
  assert(x86_abi_frame_layout(X86_ABI_WIN64, 17, 8, BIT(3) | BIT(7),
                              BIT(6) | BIT(15), &frame, NULL, 0) == X86_OK);
  assert(frame.stack_arg_bytes == 8);
  assert(frame.outgoing_shadow_bytes == 32);
  assert(frame.outgoing_natural_bytes == 40);
  assert(frame.outgoing_aligned_bytes == 48);
  assert(frame.saved_xmm_slots == 2 && frame.saved_xmm_bytes == 32);
  assert(frame.saved_xmm_offset == 48 && frame.saved_gpr_offset == 80);
  assert(frame.saved_gpr_slots == 2 && frame.saved_gpr_bytes == 16);
  assert(frame.saved_xmm_offsets[6] == 48);
  assert(frame.saved_xmm_offsets[15] == 64);
  assert(frame.saved_xmm_offsets[5] == -1);
  assert(frame.saved_gpr_offsets[3] == 80);
  assert(frame.saved_gpr_offsets[7] == 88);
  assert(frame.saved_gpr_offsets[5] == -1);
  assert(frame.local_offset == 96 && frame.frame_size == 128);
  assert(frame.stack_alignment == 16);
  assert(frame.local_offset + frame.local_aligned_bytes == frame.frame_size);
}

static void test_fail_closed(void) {
  const IrType bad_arg[] = {IR_W, IR_VOID};
  IrType many[X86_ABI_MAX_ARGS + 1];
  X86CallPlan plan;
  X86FrameLayout frame;
  char diag[160];
  size_t i;

  for (i = 0; i < X86_ABI_MAX_ARGS + 1; i++)
    many[i] = IR_W;

  assert(x86_abi_plan_call(X86_ABI_INVALID, IR_W, NULL, 0, 0, 0, &plan, diag,
                           sizeof diag) == X86_ERR_INVALID_ABI);
  assert(diag[0] != '\0' && plan.nargs == 0);

  assert(x86_abi_plan_call((X86Abi)99, IR_W, NULL, 0, 0, 0, &plan, diag,
                           sizeof diag) == X86_ERR_INVALID_ABI);
  assert(diag[0] != '\0');

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, many,
                           sizeof many / sizeof many[0], 0, 0, &plan, diag,
                           sizeof diag) == X86_ERR_TOO_MANY_ARGS);
  assert(diag[0] != '\0' && plan.nargs == 0);

  /* Exactly the limit succeeds. */
  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, many, X86_ABI_MAX_ARGS, 0, 0,
                           &plan, diag, sizeof diag) == X86_OK);
  assert(plan.nargs == X86_ABI_MAX_ARGS);
  assert(plan.stack_arg_count == X86_ABI_MAX_ARGS - 6);

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, NULL, 1, 0, 0, &plan, diag,
                           sizeof diag) == X86_ERR_INVALID_ARG);
  assert(diag[0] != '\0');
  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, NULL, 0, 0, 0, NULL, diag,
                           sizeof diag) == X86_ERR_INVALID_ARG);
  assert(diag[0] != '\0');

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_INVALID, NULL, 0, 0, 0, &plan,
                           diag, sizeof diag) == X86_ERR_INVALID_TYPE);
  assert(diag[0] != '\0');
  assert(x86_abi_plan_call(X86_ABI_WIN64, IR_W, bad_arg, 2, 0, 0, &plan, diag,
                           sizeof diag) == X86_ERR_INVALID_TYPE);
  assert(diag[0] != '\0' && plan.nargs == 0);

  assert(x86_abi_plan_call(X86_ABI_SYSV, IR_W, many, 1, 2, 1, &plan, diag,
                           sizeof diag) == X86_ERR_INVALID_VARIADIC);
  assert(diag[0] != '\0');
  /* Failure with no diagnostic buffer must still fail without crashing. */
  assert(x86_abi_plan_call(X86_ABI_INVALID, IR_W, NULL, 0, 0, 0, &plan, NULL,
                           0) == X86_ERR_INVALID_ABI);

  assert(x86_abi_frame_layout(X86_ABI_INVALID, 0, 0, 0, 0, &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_ABI);
  assert(diag[0] != '\0' && frame.frame_size == 0);

  /* Caller-saved register or RSP cannot be selected for save slots. */
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 0, BIT(0), 0, &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_SAVED_MASK);
  assert(diag[0] != '\0');
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 0, BIT(4), 0, &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_SAVED_MASK);
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 0, 0, BIT(0), &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_SAVED_MASK);
  assert(x86_abi_frame_layout(X86_ABI_WIN64, 0, 0, BIT(0), 0, &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_SAVED_MASK);
  assert(x86_abi_frame_layout(X86_ABI_WIN64, 0, 0, 0, BIT(5), &frame, diag,
                              sizeof diag) == X86_ERR_INVALID_SAVED_MASK);
  assert(x86_abi_frame_layout(X86_ABI_WIN64, 0, 0, 0, BIT(6), &frame, diag,
                              sizeof diag) == X86_OK);

  /* Overflow checks. */
  assert(x86_abi_frame_layout(X86_ABI_SYSV, SIZE_MAX, 0, 0, 0, &frame, diag,
                              sizeof diag) == X86_ERR_OVERFLOW);
  assert(diag[0] != '\0');
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, SIZE_MAX, 0, 0, &frame, diag,
                              sizeof diag) == X86_ERR_OVERFLOW);
  assert(x86_abi_frame_layout(X86_ABI_SYSV, (size_t)INT64_MAX, 8, 0, 0,
                              &frame, NULL, 0) == X86_ERR_OVERFLOW);
  assert(x86_abi_frame_layout(X86_ABI_SYSV, 0, 0, 0, 0, NULL, diag,
                              sizeof diag) == X86_ERR_INVALID_ARG);
  assert(diag[0] != '\0');
}

int main(void) {
  test_info_and_types();
  test_sysv_mixed_args();
  test_sysv_independent_class_overflow();
  test_win64_positional_args();
  test_returns_and_void();
  test_sysv_variadic();
  test_win64_variadic();
  test_register_masks();
  test_sysv_frames();
  test_win64_frames();
  test_fail_closed();
  printf("test_x86_abi: all tests passed\n");
  return 0;
}
