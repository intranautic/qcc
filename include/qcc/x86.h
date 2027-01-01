#ifndef QCC_X86_H_
#define QCC_X86_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * x86-64 machine representation and native instruction encoder.
 *
 * The encoder maps structured instructions directly to machine-code bytes.
 * It never invokes an assembler and never produces assembly text.  Emitted
 * code is accumulated in an X86Encoder together with relocation records for
 * the object writer and local-label fixups resolved by x86_encoder_finish().
 *
 * Widths: GPR operands carry 8, 16, 32 or 64 bits.  Scalar SSE operands carry
 * 32 (single) or 64 (double) bits.  XORPS/XORPD accept 32 or 64 on their XMM
 * operands; the scalar width is ignored because the opcode always acts on the
 * full 128-bit register/memory operand.  Memory operands always use 64-bit
 * addressing (no address-size override).
 *
 * Immediates: X86Op immediates remember whether they were constructed as
 * signed (x86_imm) or unsigned (x86_uimm).  A signed value must fit the signed
 * range of the encoding field; an unsigned value must fit the unsigned range
 * of a raw field, or the signed range of a sign-extended field.  In particular:
 *   - MOV r64, imm always uses the movabs form (REX.W B8+rd imm64) and accepts
 *     any 64-bit signed or unsigned constant.
 *   - MOV r/m64, imm and 64-bit ALU/TEST/IMUL immediates use a sign-extended
 *     imm32 and therefore accept only values in [-2^31, 2^31-1] (or unsigned
 *     values <= 2^31-1).  To store an arbitrary 64-bit constant in memory,
 *     materialize it into a scratch GPR with MOV r64, imm64 and then store it
 *     with MOV r/m64, r64.
 *
 * Relocations: symbolic bytes are emitted as zero and the full addend lives in
 * the relocation record.  For X86_RELOC_ABSOLUTE64 the addend is the user's
 * addend.  For X86_RELOC_PCREL32 the addend is the standard RELA addend
 * relative to the relocation field address: user addend - 4 for a trailing
 * rel32 or disp32 field, minus any immediate bytes that follow the disp32
 * field (for example a RIP-relative MOV with an imm32 has addend - 8).  For
 * X86_RELOC_TPOFFSET32 (R_X86_64_TPOFF32) the addend is the user's addend and
 * is not adjusted for instruction length.
 */

typedef enum {
  X86_REG_RAX = 0,
  X86_REG_RCX,
  X86_REG_RDX,
  X86_REG_RBX,
  X86_REG_RSP,
  X86_REG_RBP,
  X86_REG_RSI,
  X86_REG_RDI,
  X86_REG_R8,
  X86_REG_R9,
  X86_REG_R10,
  X86_REG_R11,
  X86_REG_R12,
  X86_REG_R13,
  X86_REG_R14,
  X86_REG_R15,
  X86_REG_XMM0 = 16,
  X86_REG_XMM1,
  X86_REG_XMM2,
  X86_REG_XMM3,
  X86_REG_XMM4,
  X86_REG_XMM5,
  X86_REG_XMM6,
  X86_REG_XMM7,
  X86_REG_XMM8,
  X86_REG_XMM9,
  X86_REG_XMM10,
  X86_REG_XMM11,
  X86_REG_XMM12,
  X86_REG_XMM13,
  X86_REG_XMM14,
  X86_REG_XMM15,
  X86_REG_NONE = -1
} X86Reg;

typedef enum {
  X86_WIDTH_8 = 8,
  X86_WIDTH_16 = 16,
  X86_WIDTH_32 = 32,
  X86_WIDTH_64 = 64
} X86Width;

/* Condition codes for JCC and SETCC, matching the low nibble of the opcode. */
typedef enum {
  X86_CC_O = 0,
  X86_CC_NO = 1,
  X86_CC_B = 2,
  X86_CC_AE = 3,
  X86_CC_E = 4,
  X86_CC_NE = 5,
  X86_CC_BE = 6,
  X86_CC_A = 7,
  X86_CC_S = 8,
  X86_CC_NS = 9,
  X86_CC_P = 10,
  X86_CC_NP = 11,
  X86_CC_L = 12,
  X86_CC_GE = 13,
  X86_CC_LE = 14,
  X86_CC_G = 15
} X86CC;

typedef enum {
  X86_MOV,
  X86_MOVZX,
  X86_MOVSX, /* includes MOVSXD (src 32, dst 64) */
  X86_LEA,
  X86_ADD,
  X86_SUB,
  X86_AND,
  X86_OR,
  X86_XOR,
  X86_CMP,
  X86_TEST,
  X86_IMUL,
  X86_IDIV,
  X86_DIV,
  X86_SHL,
  X86_SHR,
  X86_SAR,
  X86_NEG,
  X86_NOT,
  X86_SETCC,
  X86_JCC,
  X86_JMP,
  X86_CALL,
  X86_RET,
  X86_PUSH,
  X86_POP,
  X86_CQO,
  X86_CDQ,
  X86_XCHG,
  X86_MOVSS,
  X86_MOVSD,
  X86_ADDSS,
  X86_SUBSS,
  X86_MULSS,
  X86_DIVSS,
  X86_ADDSD,
  X86_SUBSD,
  X86_MULSD,
  X86_DIVSD,
  X86_UCOMISS,
  X86_UCOMISD,
  X86_CVTSI2SS,
  X86_CVTSI2SD,
  X86_CVTSS2SI,
  X86_CVTSD2SI,
  X86_CVTTSS2SI,
  X86_CVTTSD2SI,
  X86_CVTSS2SD,
  X86_CVTSD2SS,
  X86_XORPS,
  X86_XORPD,
  X86_LFENCE,
  X86_MFENCE,
  X86_SFENCE,
  X86_PAUSE,
  X86_RDTSC,
  X86_RDTSCP
} X86Opcode;

typedef enum {
  X86_OPK_NONE = 0,
  X86_OPK_REG,    /* reg + width */
  X86_OPK_IMM,    /* signed or unsigned immediate */
  X86_OPK_MEM,    /* base + index*scale + disp */
  X86_OPK_RIP_SYM,/* RIP-relative symbol reference: [rip + symbol + addend] */
  X86_OPK_TPOFF_SYM, /* [base + symbol@tpoff + addend]; base holds the
                      * thread pointer (R_X86_64_TPOFF32 in the disp32) */
  X86_OPK_SYMBOL, /* external symbol for direct branch/call or movabs */
  X86_OPK_LABEL   /* local label branch target */
} X86OpKind;

typedef struct {
  uint64_t value;
  bool is_signed;
} X86Imm;

typedef enum {
  X86_SEG_NONE = 0,
  X86_SEG_FS = 1
} X86Seg;

typedef struct {
  X86Reg base;   /* X86_REG_NONE when absent */
  X86Reg index;  /* X86_REG_NONE when absent; X86_REG_RSP is invalid */
  uint8_t scale; /* 0 or 1 when index is absent, otherwise 1, 2, 4 or 8 */
  int32_t disp;
  X86Seg seg;    /* segment override prefix, FS is 0x64 */
} X86Mem;

typedef struct X86Op {
  X86OpKind kind;
  X86Width width;
  union {
    X86Reg reg;
    X86Imm imm;
    X86Mem mem;
    struct {
      const char *name;
      int32_t addend;
      X86Reg base; /* X86_OPK_TPOFF_SYM base register */
    } sym;
  } u;
} X86Op;

/*
 * Operand placement: binary instructions use dst and src.  One-operand
 * instructions (NEG, NOT, DIV, IDIV, PUSH, POP, SETCC, RET's optional
 * immediate) use dst.  IMUL uses dst only for one operand, dst/src for the
 * two-operand form (src may be an immediate, treated as dst * imm), and
 * dst/src/src2 for the three-operand form with an immediate src2.  Branch
 * targets live in dst.  JCC and SETCC read cc.
 */
typedef struct {
  X86Opcode op;
  X86CC cc; /* X86_JCC / X86_SETCC only */
  X86Op dst;
  X86Op src;
  X86Op src2; /* third operand for three-operand IMUL */
} X86Inst;

/* Operand constructors.  kind defaults to X86_OPK_NONE for a zeroed X86Op. */
X86Op x86_reg(X86Reg reg, X86Width width);
X86Op x86_imm(int64_t value);
X86Op x86_uimm(uint64_t value);
X86Op x86_mem(X86Width width, X86Reg base, X86Reg index, uint8_t scale,
              int32_t disp);
X86Op x86_mem_base(X86Width width, X86Reg base, int32_t disp);
X86Op x86_fs_base(X86Width width, int32_t disp);
X86Op x86_rip_sym(X86Width width, const char *symbol, int32_t addend);
X86Op x86_tpoff_sym(X86Width width, X86Reg base, const char *symbol,
                    int32_t addend);
X86Op x86_symbol(const char *symbol, int32_t addend);
X86Op x86_label(const char *name);

/* Instruction constructors. */
X86Inst x86_inst0(X86Opcode op);
X86Inst x86_inst1(X86Opcode op, X86Op dst);
X86Inst x86_inst2(X86Opcode op, X86Op dst, X86Op src);
X86Inst x86_inst3(X86Opcode op, X86Op dst, X86Op src, X86Op src2);
X86Inst x86_inst_cc(X86Opcode op, X86CC cc, X86Op dst);

typedef enum {
  X86_RELOC_ABSOLUTE64, /* 8-byte absolute address, R_X86_64_64 style */
  X86_RELOC_PCREL32,    /* 4-byte PC-relative displacement, R_X86_64_PC32 style */
  X86_RELOC_TPOFFSET32  /* 4-byte TLS offset from %fs:0, R_X86_64_TPOFF32 */
} X86RelocEncoding;

typedef struct {
  X86RelocEncoding kind;
  const char *symbol; /* owned by the encoder; valid until free */
  size_t offset;      /* byte offset from the start of the code buffer */
  int64_t addend;
} X86Reloc;

typedef struct X86Encoder X86Encoder;

X86Encoder *x86_encoder_new(void);
void x86_encoder_free(X86Encoder *enc);

/*
 * Define a local label at the current code offset.  Labels may be defined
 * before or after the branches that reference them; duplicate definitions,
 * undefined references and out-of-range branch displacements are errors.
 */
int x86_label_define(X86Encoder *enc, const char *name);

/*
 * Encode one instruction and append it.  Returns 0 on success, -1 on error.
 * On error no bytes are appended and the encoder becomes failed: subsequent
 * emits and finish fail until it is freed.  The error text is available from
 * x86_encoder_error().
 */
int x86_emit(X86Encoder *enc, const X86Inst *inst);

/*
 * Resolve all local-label branches.  Must be called before reading final code
 * bytes when any label branch was emitted.  Returns 0 on success, -1 if an
 * earlier emit failed, a referenced label is undefined, or a displacement
 * does not fit rel32.
 */
int x86_encoder_finish(X86Encoder *enc);

const uint8_t *x86_encoder_code(const X86Encoder *enc);
size_t x86_encoder_code_size(const X86Encoder *enc);
size_t x86_encoder_reloc_count(const X86Encoder *enc);
const X86Reloc *x86_encoder_reloc(const X86Encoder *enc, size_t index);
const X86Reloc *x86_encoder_relocs(const X86Encoder *enc);
/* Returns an empty string when no error is pending, NULL when enc is NULL. */
const char *x86_encoder_error(const X86Encoder *enc);

#endif /* QCC_X86_H_ */
