#ifndef QCC_X86_ABI_H_
#define QCC_X86_ABI_H_

#include <stddef.h>
#include <stdint.h>

#include "qcc/llir.h"

/*
 * x86-64 ABI classification and stack-frame planning for scalar LLIR values.
 *
 * Supported ABIs:
 *   System V AMD64 (x86_64-unknown-linux-gnu and compatible)
 *   Microsoft x64 / Win64 (x86_64-w64-mingw32 and Windows)
 *
 * Register indexing
 * -----------------
 * GPR indices are fixed for both ABIs:
 *   0=rax  1=rcx  2=rdx  3=rbx  4=rsp  5=rbp  6=rsi  7=rdi
 *   8=r8   9=r9  10=r10 11=r11 12=r12 13=r13 14=r14 15=r15
 * XMM registers use their architectural numbers 0..15 (XMM0..XMM15).
 * An XMM index is independent of the GPR index with the same number.
 *
 * Argument/return locations
 * -------------------------
 * Each scalar argument is classified as integer/pointer (IR_W, IR_L, IR_PTR)
 * or floating point (IR_S, IR_D).  Aggregates are not represented by the
 * scalar LLIR types and are out of scope.
 *
 * For a register argument (X86_LOC_GPR or X86_LOC_XMM), reg is the register
 * index above.  For a stack argument (X86_LOC_STACK), stack_offset is a
 * nonnegative byte offset from the outgoing argument area base: the caller's
 * RSP at the call instruction, before CALL pushes the return address.  Add 8
 * for the equivalent callee-entry-RSP offset.
 *
 *   SysV:  first stack argument is at call-site RSP + 0.
 *   Win64: first stack argument is at call-site RSP + 32 (after shadow space).
 *
 * Each stack slot is 8 bytes.  Win64 home_offset is also relative to the
 * call-site RSP: it is the offset of the argument's 8-byte home slot in the
 * 32-byte shadow space (0, 8, 16, or 24 for positions 0..3); it is -1 when
 * the argument has no home slot.  In the callee's entry frame those slots are
 * at RSP + 8 .. RSP + 39 (shadow space) and the first stack argument is at
 * RSP + 40.
 *
 * Frame layout convention
 * -----------------------
 * x86_abi_frame_layout() uses a frame-pointer prologue:
 *
 *   push rbp
 *   mov  rbp, rsp
 *   sub  rsp, frame_size
 *
 * Frame offsets returned in X86FrameLayout are nonnegative bytes from the
 * post-prologue RSP, which is the lowest address of the allocated frame.
 * frame_size is always a multiple of 16, so RSP is 16-byte aligned at every
 * call site inside the function.  The equivalent RBP-relative offset is
 * rsp_offset - frame_size (negative for every byte inside the frame); use
 * x86_abi_frame_rbp_offset().  Return address and saved RBP live at RBP+8
 * and RBP and are not part of frame_size.
 *
 * Frame from low address to high address:
 *   [RSP + outgoing_offset]   outgoing argument area, always at RSP
 *   [RSP + saved_xmm_offset]  saved XMM slots, 16 bytes each
 *   [RSP + saved_gpr_offset]  saved GPR slots, 8 bytes each
 *   [RSP + local_offset]      local area, 16-byte aligned
 *
 * The frame size includes padding after the outgoing argument slots and
 * after saved-register slots so every section is naturally aligned.
 */

#define X86_ABI_MAX_ARGS 64
#define X86_ABI_STACK_SLOT_BYTES 8
#define X86_ABI_STACK_ALIGNMENT 16
#define X86_ABI_WIN64_SHADOW_BYTES 32
#define X86_ABI_SYSV_VA_REG_SAVE_BYTES 176

typedef enum {
  X86_ABI_INVALID = 0,
  X86_ABI_SYSV = 1,
  X86_ABI_WIN64 = 2
} X86Abi;

typedef enum {
  X86_OK = 0,
  X86_ERR_INVALID_ABI = -1,
  X86_ERR_INVALID_TYPE = -2,
  X86_ERR_TOO_MANY_ARGS = -3,
  X86_ERR_INVALID_ARG = -4,
  X86_ERR_INVALID_VARIADIC = -5,
  X86_ERR_INVALID_SAVED_MASK = -6,
  X86_ERR_OVERFLOW = -7
} X86Status;

typedef enum {
  X86_ABI_CLASS_NONE = 0, /* void return only */
  X86_ABI_CLASS_INT,      /* IR_W, IR_L, IR_PTR */
  X86_ABI_CLASS_FP        /* IR_S, IR_D */
} X86AbiClass;

typedef enum {
  X86_LOC_NONE = 0,
  X86_LOC_GPR,
  X86_LOC_XMM,
  X86_LOC_STACK
} X86LocKind;

typedef struct {
  X86Abi abi;
  const char *name;
  /* SysV: full argument register order with indices 0..5 / 0..7.
   * Win64: positional register for each of positions 0..3. */
  unsigned gp_arg_regs[6];
  size_t gp_arg_count;
  unsigned xmm_arg_regs[8];
  size_t xmm_arg_count;
  unsigned gp_return_reg;
  unsigned xmm_return_reg;
  uint32_t callee_saved_gpr_mask;
  uint32_t caller_saved_gpr_mask;
  uint32_t callee_saved_xmm_mask;
  uint32_t caller_saved_xmm_mask;
  size_t shadow_space_bytes;
  size_t stack_arg_offset; /* from call-site RSP */
  size_t stack_slot_bytes;
  size_t stack_alignment;
  size_t va_register_save_bytes;
  size_t va_register_save_align;
} X86AbiInfo;

typedef struct {
  IrType type;
  X86AbiClass cls;
  X86LocKind kind;
  unsigned reg;          /* GPR or XMM index when kind != STACK */
  X86LocKind dup_kind;   /* Win64 varargs FP arg: X86_LOC_GPR duplicate */
  unsigned dup_reg;      /* positional GPR index when dup_kind == GPR */
  int64_t stack_offset;  /* nonnegative from call-site RSP, or -1 */
  int64_t home_offset;   /* Win64 home slot from call-site RSP, or -1 */
  size_t stack_slot;     /* stack slot index when kind == STACK */
} X86ArgLoc;

typedef struct {
  IrType type;
  X86AbiClass cls;
  X86LocKind kind;
  unsigned reg; /* GPR or XMM index when kind != NONE */
} X86ReturnLoc;

/*
 * Variadic call requirements.
 *
 * SysV:
 *   al is the number of XMM argument registers used (0..8) and must be
 *   loaded into AL for a variadic call (al_required == 1).  A variadic callee
 *   needs a 176-byte, 16-byte-aligned register save area (6 GPR slots at
 *   offsets 0..47 followed by 8 XMM slots at offsets 48..175).
 *
 * Win64:
 *   AL is unused.  Every call has a 32-byte shadow space.  That same 32-byte
 *   home area is the register save area used by a variadic callee for the
 *   first four GPR arguments.  For variadic calls, FP arguments in positions
 *   0..3 are passed in both their positional XMM register and the positional
 *   GPR (fp_duplicated_in_gpr == 1; see X86ArgLoc.dup_*), so only GPR home
 *   slots are needed.
 */
typedef struct {
  int is_variadic;
  size_t named_args;
  unsigned xmm_reg_count;
  unsigned al; /* SysV: XMM register count; Win64: 0 */
  int al_required;
  int fp_duplicated_in_gpr;
  size_t shadow_space_bytes;
  size_t register_save_area_bytes;
  size_t register_save_area_align;
} X86VariadicInfo;

typedef struct {
  X86Abi abi;
  size_t nargs;
  X86ArgLoc args[X86_ABI_MAX_ARGS]; /* only [0, nargs) are valid */
  X86ReturnLoc ret;
  X86VariadicInfo var;
  unsigned gp_regs_used;
  unsigned xmm_regs_used;
  size_t stack_arg_count;
  size_t stack_arg_bytes;    /* stack_arg_count * 8, excludes shadow space */
  size_t shadow_space_bytes; /* Win64: 32, SysV: 0 */
  size_t outgoing_arg_bytes; /* shadow_space_bytes + stack_arg_bytes */
} X86CallPlan;

typedef struct {
  X86Abi abi;
  size_t requested_local_bytes;
  size_t local_natural_bytes; /* round_up(requested, 8) */
  size_t local_aligned_bytes; /* round_up(requested, 16) */
  size_t requested_stack_arg_bytes;
  size_t stack_arg_bytes; /* requested rounded up to 8 */
  uint32_t saved_gpr_mask;
  uint32_t saved_xmm_mask;
  size_t saved_gpr_slots;
  size_t saved_xmm_slots;
  size_t saved_gpr_bytes;
  size_t saved_xmm_bytes;
  size_t outgoing_shadow_bytes;
  size_t outgoing_natural_bytes; /* shadow + stack_arg_bytes */
  size_t outgoing_aligned_bytes; /* outgoing_natural rounded up to 16 */
  size_t stack_alignment;
  size_t outgoing_offset; /* always 0, from RSP */
  size_t saved_xmm_offset; /* from RSP, 16-byte aligned */
  size_t saved_gpr_offset; /* from RSP */
  size_t local_offset;     /* from RSP, 16-byte aligned */
  size_t frame_size;       /* multiple of 16 */
  int64_t saved_gpr_offsets[16]; /* RSP-relative, -1 if not saved */
  int64_t saved_xmm_offsets[16]; /* RSP-relative, -1 if not saved */
} X86FrameLayout;

/* ABI metadata and register tables.  Return NULL for an invalid ABI. */
const X86AbiInfo *x86_abi_info(X86Abi abi);
const char *x86_abi_name(X86Abi abi);
const char *x86_gpr_name(unsigned reg);
const char *x86_xmm_name(unsigned reg);

uint32_t x86_abi_callee_saved_gpr_mask(X86Abi abi);
uint32_t x86_abi_caller_saved_gpr_mask(X86Abi abi);
uint32_t x86_abi_callee_saved_xmm_mask(X86Abi abi);
uint32_t x86_abi_caller_saved_xmm_mask(X86Abi abi);

/* Classify a scalar LLIR type.  IR_VOID maps to X86_ABI_CLASS_NONE. */
X86Status x86_abi_classify_type(IrType type, X86AbiClass *out);

/*
 * Plan a call.  named_args must not exceed nargs; for a variadic call it is
 * the number of fixed/named arguments preceding the ellipsis.  On failure
 * *out is zeroed and diag (when non-NULL and diag_cap > 0) holds a message.
 * On success diag is set to the empty string.
 */
X86Status x86_abi_plan_call(X86Abi abi, IrType return_type,
                            const IrType *arg_types, size_t nargs,
                            size_t named_args, int is_variadic,
                            X86CallPlan *out, char *diag, size_t diag_cap);

/*
 * Plan a frame.  local_bytes is the required local storage; stack_arg_bytes
 * is the outgoing stack-passed argument bytes for calls made by the function
 * (excluding the Win64 shadow space, which is added automatically).
 * saved_*_mask must be a subset of the ABI's callee-saved register mask;
 * selected registers get slots in ascending register-index order.
 */
X86Status x86_abi_frame_layout(X86Abi abi, size_t local_bytes,
                               size_t stack_arg_bytes,
                               uint32_t saved_gpr_mask,
                               uint32_t saved_xmm_mask,
                               X86FrameLayout *out, char *diag,
                               size_t diag_cap);

/* Convert an RSP-relative frame offset to the equivalent RBP-relative
 * offset under the documented push-rbp prologue. */
X86Status x86_abi_frame_rbp_offset(const X86FrameLayout *layout,
                                   size_t rsp_offset, int64_t *out);

#endif /* QCC_X86_ABI_H_ */
