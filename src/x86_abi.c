#include "qcc/x86_abi.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define GPR_BIT(reg) (UINT32_C(1) << (reg))

static const X86AbiInfo sysv_info = {
    .abi = X86_ABI_SYSV,
    .name = "sysv-amd64",
    .gp_arg_regs = {7, 6, 2, 1, 8, 9}, /* rdi rsi rdx rcx r8 r9 */
    .gp_arg_count = 6,
    .xmm_arg_regs = {0, 1, 2, 3, 4, 5, 6, 7},
    .xmm_arg_count = 8,
    .gp_return_reg = 0, /* rax */
    .xmm_return_reg = 0,
    .callee_saved_gpr_mask =
        GPR_BIT(3) | GPR_BIT(5) | GPR_BIT(12) | GPR_BIT(13) | GPR_BIT(14) |
        GPR_BIT(15), /* rbx rbp r12 r13 r14 r15 */
    .caller_saved_gpr_mask = GPR_BIT(0) | GPR_BIT(1) | GPR_BIT(2) |
                             GPR_BIT(6) | GPR_BIT(7) | GPR_BIT(8) |
                             GPR_BIT(9) | GPR_BIT(10) | GPR_BIT(11),
    .callee_saved_xmm_mask = 0,
    .caller_saved_xmm_mask = 0xFFFFu,
    .shadow_space_bytes = 0,
    .stack_arg_offset = 0,
    .stack_slot_bytes = X86_ABI_STACK_SLOT_BYTES,
    .stack_alignment = X86_ABI_STACK_ALIGNMENT,
    .va_register_save_bytes = X86_ABI_SYSV_VA_REG_SAVE_BYTES,
    .va_register_save_align = X86_ABI_STACK_ALIGNMENT,
};

static const X86AbiInfo win64_info = {
    .abi = X86_ABI_WIN64,
    .name = "win64",
    /* Positional slots: rcx, rdx, r8, r9. */
    .gp_arg_regs = {1, 2, 8, 9, 0, 0},
    .gp_arg_count = 4,
    /* Positional slots: xmm0, xmm1, xmm2, xmm3. */
    .xmm_arg_regs = {0, 1, 2, 3, 0, 0, 0, 0},
    .xmm_arg_count = 4,
    .gp_return_reg = 0, /* rax */
    .xmm_return_reg = 0,
    .callee_saved_gpr_mask =
        GPR_BIT(3) | GPR_BIT(5) | GPR_BIT(6) | GPR_BIT(7) | GPR_BIT(12) |
        GPR_BIT(13) | GPR_BIT(14) | GPR_BIT(15), /* rbx rbp rsi rdi r12-r15 */
    .caller_saved_gpr_mask = GPR_BIT(0) | GPR_BIT(1) | GPR_BIT(2) |
                             GPR_BIT(8) | GPR_BIT(9) | GPR_BIT(10) |
                             GPR_BIT(11),
    .callee_saved_xmm_mask = 0xFFC0u, /* xmm6..xmm15 */
    .caller_saved_xmm_mask = 0x003Fu, /* xmm0..xmm5 */
    .shadow_space_bytes = X86_ABI_WIN64_SHADOW_BYTES,
    .stack_arg_offset = X86_ABI_WIN64_SHADOW_BYTES,
    .stack_slot_bytes = X86_ABI_STACK_SLOT_BYTES,
    .stack_alignment = X86_ABI_STACK_ALIGNMENT,
    .va_register_save_bytes = X86_ABI_WIN64_SHADOW_BYTES,
    .va_register_save_align = X86_ABI_STACK_SLOT_BYTES,
};

static const char *const gpr_names[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
};

static const char *const xmm_names[16] = {
    "xmm0",  "xmm1",  "xmm2",  "xmm3",  "xmm4",  "xmm5",  "xmm6",  "xmm7",
    "xmm8",  "xmm9",  "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
};

const X86AbiInfo *x86_abi_info(X86Abi abi) {
  if (abi == X86_ABI_SYSV)
    return &sysv_info;
  if (abi == X86_ABI_WIN64)
    return &win64_info;
  return NULL;
}

const char *x86_abi_name(X86Abi abi) {
  const X86AbiInfo *info = x86_abi_info(abi);
  return info ? info->name : "invalid";
}

const char *x86_gpr_name(unsigned reg) {
  return reg < 16 ? gpr_names[reg] : NULL;
}

const char *x86_xmm_name(unsigned reg) {
  return reg < 16 ? xmm_names[reg] : NULL;
}

uint32_t x86_abi_callee_saved_gpr_mask(X86Abi abi) {
  const X86AbiInfo *info = x86_abi_info(abi);
  return info ? info->callee_saved_gpr_mask : 0;
}

uint32_t x86_abi_caller_saved_gpr_mask(X86Abi abi) {
  const X86AbiInfo *info = x86_abi_info(abi);
  return info ? info->caller_saved_gpr_mask : 0;
}

uint32_t x86_abi_callee_saved_xmm_mask(X86Abi abi) {
  const X86AbiInfo *info = x86_abi_info(abi);
  return info ? info->callee_saved_xmm_mask : 0;
}

uint32_t x86_abi_caller_saved_xmm_mask(X86Abi abi) {
  const X86AbiInfo *info = x86_abi_info(abi);
  return info ? info->caller_saved_xmm_mask : 0;
}

X86Status x86_abi_classify_type(IrType type, X86AbiClass *out) {
  if (!out)
    return X86_ERR_INVALID_ARG;
  switch (type) {
  case IR_W:
  case IR_L:
  case IR_PTR:
    *out = X86_ABI_CLASS_INT;
    return X86_OK;
  case IR_S:
  case IR_D:
    *out = X86_ABI_CLASS_FP;
    return X86_OK;
  case IR_VOID:
    *out = X86_ABI_CLASS_NONE;
    return X86_OK;
  default:
    return X86_ERR_INVALID_TYPE;
  }
}

static X86Status fail_status(X86Status status, char *diag, size_t diag_cap,
                             const char *fmt, ...) {
  if (diag && diag_cap) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(diag, diag_cap, fmt, args);
    va_end(args);
  }
  return status;
}

static int align_up_size(size_t value, size_t align, size_t *out) {
  if (!align || (align & (align - 1)) || !out)
    return 0;
  if (value > SIZE_MAX - (align - 1))
    return 0;
  *out = (value + align - 1) & ~(align - 1);
  return 1;
}

static int add_size(size_t a, size_t b, size_t *out) {
  if (!out || a > SIZE_MAX - b)
    return 0;
  *out = a + b;
  return 1;
}

static size_t popcount16(uint32_t mask) {
  size_t count = 0;
  unsigned reg;
  for (reg = 0; reg < 16; reg++) {
    if (mask & GPR_BIT(reg))
      count++;
  }
  return count;
}

X86Status x86_abi_plan_call(X86Abi abi, IrType return_type,
                            const IrType *arg_types, size_t nargs,
                            size_t named_args, int is_variadic,
                            X86CallPlan *out, char *diag, size_t diag_cap) {
  X86CallPlan plan;
  const X86AbiInfo *info;
  X86AbiClass ret_cls;
  X86Status status;
  size_t i;
  size_t gp_next = 0;
  size_t xmm_next = 0;
  size_t stack_next = 0;
  unsigned gp_used = 0;
  unsigned xmm_used = 0;

  if (diag && diag_cap)
    diag[0] = '\0';
  if (!out)
    return fail_status(X86_ERR_INVALID_ARG, diag, diag_cap,
                       "call plan output is null");
  memset(out, 0, sizeof *out);

  info = x86_abi_info(abi);
  if (!info)
    return fail_status(X86_ERR_INVALID_ABI, diag, diag_cap,
                       "invalid x86-64 ABI %d", (int)abi);
  if (nargs > X86_ABI_MAX_ARGS)
    return fail_status(X86_ERR_TOO_MANY_ARGS, diag, diag_cap,
                       "too many arguments: %zu exceeds limit %d", nargs,
                       X86_ABI_MAX_ARGS);
  if (nargs > 0 && !arg_types)
    return fail_status(X86_ERR_INVALID_ARG, diag, diag_cap,
                       "argument type array is null for %zu arguments", nargs);
  if (named_args > nargs)
    return fail_status(X86_ERR_INVALID_VARIADIC, diag, diag_cap,
                       "named argument count %zu exceeds argument count %zu",
                       named_args, nargs);

  status = x86_abi_classify_type(return_type, &ret_cls);
  if (status != X86_OK)
    return fail_status(X86_ERR_INVALID_TYPE, diag, diag_cap,
                       "invalid return type %d", (int)return_type);

  memset(&plan, 0, sizeof plan);
  plan.abi = abi;
  plan.nargs = nargs;
  plan.ret.type = return_type;
  plan.ret.cls = ret_cls;
  if (ret_cls == X86_ABI_CLASS_INT) {
    plan.ret.kind = X86_LOC_GPR;
    plan.ret.reg = info->gp_return_reg;
  } else if (ret_cls == X86_ABI_CLASS_FP) {
    plan.ret.kind = X86_LOC_XMM;
    plan.ret.reg = info->xmm_return_reg;
  } else {
    plan.ret.kind = X86_LOC_NONE;
    plan.ret.reg = 0;
  }

  for (i = 0; i < nargs; i++) {
    X86ArgLoc *loc = &plan.args[i];
    X86AbiClass cls;
    status = x86_abi_classify_type(arg_types[i], &cls);
    if (status != X86_OK || cls == X86_ABI_CLASS_NONE)
      return fail_status(X86_ERR_INVALID_TYPE, diag, diag_cap,
                         "argument %zu has invalid type %d", i,
                         (int)arg_types[i]);
    loc->type = arg_types[i];
    loc->cls = cls;
    loc->dup_kind = X86_LOC_NONE;
    loc->dup_reg = 0;
    loc->stack_offset = -1;
    loc->home_offset = -1;
    loc->stack_slot = 0;

    if (abi == X86_ABI_SYSV) {
      if (cls == X86_ABI_CLASS_INT && gp_next < info->gp_arg_count) {
        loc->kind = X86_LOC_GPR;
        loc->reg = info->gp_arg_regs[gp_next++];
      } else if (cls == X86_ABI_CLASS_FP && xmm_next < info->xmm_arg_count) {
        loc->kind = X86_LOC_XMM;
        loc->reg = info->xmm_arg_regs[xmm_next++];
      } else {
        loc->kind = X86_LOC_STACK;
        loc->stack_slot = stack_next;
        loc->stack_offset =
            (int64_t)(stack_next * X86_ABI_STACK_SLOT_BYTES);
        stack_next++;
      }
    } else {
      /* Win64 positional rule: positions 0..3 each have a dedicated GPR/XMM
       * slot pair; no register class compacts around missing arguments. */
      if (i < info->gp_arg_count) {
        loc->home_offset = (int64_t)(i * X86_ABI_STACK_SLOT_BYTES);
        if (cls == X86_ABI_CLASS_INT) {
          loc->kind = X86_LOC_GPR;
          loc->reg = info->gp_arg_regs[i];
          gp_used++;
        } else {
          loc->kind = X86_LOC_XMM;
          loc->reg = info->xmm_arg_regs[i];
          xmm_used++;
          if (is_variadic) {
            /* Varargs: FP argument is also passed in the positional GPR so
             * the callee can read it from the GPR home area. */
            loc->dup_kind = X86_LOC_GPR;
            loc->dup_reg = info->gp_arg_regs[i];
            gp_used++;
          }
        }
      } else {
        size_t pos = i - info->gp_arg_count;
        loc->kind = X86_LOC_STACK;
        loc->stack_slot = pos;
        loc->stack_offset =
            (int64_t)(info->stack_arg_offset +
                      pos * X86_ABI_STACK_SLOT_BYTES);
        stack_next++;
      }
    }
  }

  if (abi == X86_ABI_SYSV) {
    gp_used = (unsigned)gp_next;
    xmm_used = (unsigned)xmm_next;
  }
  plan.gp_regs_used = gp_used;
  plan.xmm_regs_used = xmm_used;
  plan.stack_arg_count = stack_next;
  plan.stack_arg_bytes = stack_next * X86_ABI_STACK_SLOT_BYTES;
  plan.shadow_space_bytes = info->shadow_space_bytes;
  plan.outgoing_arg_bytes = plan.shadow_space_bytes + plan.stack_arg_bytes;

  plan.var.is_variadic = is_variadic ? 1 : 0;
  plan.var.named_args = named_args;
  plan.var.xmm_reg_count = xmm_used;
  plan.var.shadow_space_bytes = info->shadow_space_bytes;
  if (abi == X86_ABI_SYSV) {
    plan.var.al = xmm_used;
    plan.var.al_required = is_variadic ? 1 : 0;
    plan.var.fp_duplicated_in_gpr = 0;
    plan.var.register_save_area_bytes =
        is_variadic ? X86_ABI_SYSV_VA_REG_SAVE_BYTES : 0;
    plan.var.register_save_area_align = X86_ABI_STACK_ALIGNMENT;
  } else {
    plan.var.al = 0;
    plan.var.al_required = 0;
    plan.var.fp_duplicated_in_gpr = is_variadic ? 1 : 0;
    plan.var.register_save_area_bytes = X86_ABI_WIN64_SHADOW_BYTES;
    plan.var.register_save_area_align = X86_ABI_STACK_SLOT_BYTES;
  }

  *out = plan;
  return X86_OK;
}

X86Status x86_abi_frame_layout(X86Abi abi, size_t local_bytes,
                               size_t stack_arg_bytes,
                               uint32_t saved_gpr_mask,
                               uint32_t saved_xmm_mask,
                               X86FrameLayout *out, char *diag,
                               size_t diag_cap) {
  X86FrameLayout layout;
  const X86AbiInfo *info;
  size_t saved_xmm_end;
  size_t saved_gpr_end;
  unsigned reg;
  size_t slot;

  if (diag && diag_cap)
    diag[0] = '\0';
  if (!out)
    return fail_status(X86_ERR_INVALID_ARG, diag, diag_cap,
                       "frame layout output is null");
  memset(out, 0, sizeof *out);

  info = x86_abi_info(abi);
  if (!info)
    return fail_status(X86_ERR_INVALID_ABI, diag, diag_cap,
                       "invalid x86-64 ABI %d", (int)abi);
  if (saved_gpr_mask & ~info->callee_saved_gpr_mask)
    return fail_status(X86_ERR_INVALID_SAVED_MASK, diag, diag_cap,
                       "saved GPR mask 0x%x is not a subset of callee-saved "
                       "mask 0x%x",
                       (unsigned)saved_gpr_mask,
                       (unsigned)info->callee_saved_gpr_mask);
  if (saved_xmm_mask & ~info->callee_saved_xmm_mask)
    return fail_status(X86_ERR_INVALID_SAVED_MASK, diag, diag_cap,
                       "saved XMM mask 0x%x is not a subset of callee-saved "
                       "mask 0x%x",
                       (unsigned)saved_xmm_mask,
                       (unsigned)info->callee_saved_xmm_mask);

  memset(&layout, 0, sizeof layout);
  layout.abi = abi;
  layout.requested_local_bytes = local_bytes;
  layout.requested_stack_arg_bytes = stack_arg_bytes;
  layout.saved_gpr_mask = saved_gpr_mask;
  layout.saved_xmm_mask = saved_xmm_mask;
  layout.saved_gpr_slots = popcount16(saved_gpr_mask);
  layout.saved_xmm_slots = popcount16(saved_xmm_mask);
  layout.saved_gpr_bytes = layout.saved_gpr_slots * X86_ABI_STACK_SLOT_BYTES;
  layout.saved_xmm_bytes = layout.saved_xmm_slots * X86_ABI_STACK_ALIGNMENT;

  if (!align_up_size(local_bytes, X86_ABI_STACK_SLOT_BYTES,
                     &layout.local_natural_bytes) ||
      !align_up_size(local_bytes, X86_ABI_STACK_ALIGNMENT,
                     &layout.local_aligned_bytes) ||
      !align_up_size(stack_arg_bytes, X86_ABI_STACK_SLOT_BYTES,
                     &layout.stack_arg_bytes))
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "local or stack argument size overflows");
  if (layout.local_aligned_bytes > (size_t)INT64_MAX ||
      layout.stack_arg_bytes > (size_t)INT64_MAX)
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "frame section exceeds addressable offset range");

  layout.outgoing_shadow_bytes = info->shadow_space_bytes;
  layout.stack_alignment = info->stack_alignment;
  layout.outgoing_offset = 0;
  if (!add_size(layout.outgoing_shadow_bytes, layout.stack_arg_bytes,
                &layout.outgoing_natural_bytes) ||
      !align_up_size(layout.outgoing_natural_bytes, X86_ABI_STACK_ALIGNMENT,
                     &layout.outgoing_aligned_bytes))
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "outgoing argument area overflows");

  layout.saved_xmm_offset = layout.outgoing_aligned_bytes;
  if (!add_size(layout.saved_xmm_offset, layout.saved_xmm_bytes,
                &saved_xmm_end))
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "saved XMM area overflows");
  layout.saved_gpr_offset = saved_xmm_end;
  if (!add_size(layout.saved_gpr_offset, layout.saved_gpr_bytes,
                &saved_gpr_end) ||
      !align_up_size(saved_gpr_end, X86_ABI_STACK_ALIGNMENT,
                     &layout.local_offset))
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "saved register area overflows");
  if (!add_size(layout.local_offset, layout.local_aligned_bytes,
                &layout.frame_size) ||
      !align_up_size(layout.frame_size, X86_ABI_STACK_ALIGNMENT,
                     &layout.frame_size) ||
      layout.frame_size > (size_t)INT64_MAX)
    return fail_status(X86_ERR_OVERFLOW, diag, diag_cap,
                       "frame size overflows");

  for (reg = 0; reg < 16; reg++) {
    layout.saved_gpr_offsets[reg] = -1;
    layout.saved_xmm_offsets[reg] = -1;
  }
  slot = 0;
  for (reg = 0; reg < 16; reg++) {
    if (saved_gpr_mask & GPR_BIT(reg)) {
      layout.saved_gpr_offsets[reg] =
          (int64_t)(layout.saved_gpr_offset +
                    slot * X86_ABI_STACK_SLOT_BYTES);
      slot++;
    }
  }
  slot = 0;
  for (reg = 0; reg < 16; reg++) {
    if (saved_xmm_mask & GPR_BIT(reg)) {
      layout.saved_xmm_offsets[reg] =
          (int64_t)(layout.saved_xmm_offset +
                    slot * X86_ABI_STACK_ALIGNMENT);
      slot++;
    }
  }

  *out = layout;
  return X86_OK;
}

X86Status x86_abi_frame_rbp_offset(const X86FrameLayout *layout,
                                   size_t rsp_offset, int64_t *out) {
  if (!layout || !out)
    return X86_ERR_INVALID_ARG;
  if (layout->frame_size > (size_t)INT64_MAX ||
      rsp_offset > (size_t)INT64_MAX || rsp_offset > layout->frame_size)
    return X86_ERR_INVALID_ARG;
  *out = (int64_t)rsp_offset - (int64_t)layout->frame_size;
  return X86_OK;
}
