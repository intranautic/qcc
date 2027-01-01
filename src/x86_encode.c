#include "qcc/x86.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char *name;
  size_t offset;
} LabelEntry;

typedef struct {
  char *label;
  size_t offset;
} FixupEntry;

struct X86Encoder {
  uint8_t *code;
  size_t code_len;
  size_t code_cap;
  X86Reloc *relocs;
  size_t reloc_len;
  size_t reloc_cap;
  FixupEntry *fixups;
  size_t fixup_len;
  size_t fixup_cap;
  LabelEntry *labels;
  size_t label_len;
  size_t label_cap;
  char error[256];
  bool failed;
  bool finished;
};

typedef struct {
  uint8_t modrm;
  bool has_sib;
  uint8_t sib;
  int disp_size; /* 0, 1 or 4 */
  int32_t disp;
  bool rex_r;
  bool rex_x;
  bool rex_b;
  bool force_rex;
  bool symbolic;
  X86RelocEncoding reloc_kind;
  const char *reloc_symbol;
  int64_t reloc_addend; /* user addend before PC-relative adjustment */
  uint8_t seg_prefix;
} RmPlan;

typedef struct {
  uint8_t bytes[32];
  size_t len;
  bool has_reloc;
  X86RelocEncoding reloc_kind;
  const char *reloc_symbol;
  int64_t reloc_addend;
  size_t reloc_offset;
  size_t reloc_field_end;
  bool has_fixup;
  const char *fixup_label;
  size_t fixup_offset;
} InstBuf;

typedef struct {
  InstBuf b;
  bool overflow;
} Emit;

static bool enc_fail(X86Encoder *enc, const char *fmt, ...) {
  if (enc != NULL) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(enc->error, sizeof enc->error, fmt, ap);
    va_end(ap);
    enc->failed = true;
  }
  return false;
}

static char *dup_name(const char *s) {
  size_t n = strlen(s) + 1;
  char *copy = malloc(n);
  if (copy != NULL) memcpy(copy, s, n);
  return copy;
}

static bool reserve_code(X86Encoder *enc, size_t extra) {
  size_t need;
  size_t cap;
  uint8_t *p;
  if (extra > SIZE_MAX - enc->code_len)
    return enc_fail(enc, "code buffer size overflow");
  need = enc->code_len + extra;
  if (need <= enc->code_cap) return true;
  cap = enc->code_cap != 0 ? enc->code_cap : 64;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  p = realloc(enc->code, cap);
  if (p == NULL) return enc_fail(enc, "out of memory");
  enc->code = p;
  enc->code_cap = cap;
  return true;
}

static bool reserve_relocs(X86Encoder *enc, size_t extra) {
  size_t need;
  size_t cap;
  X86Reloc *p;
  if (extra > SIZE_MAX - enc->reloc_len)
    return enc_fail(enc, "relocation table size overflow");
  need = enc->reloc_len + extra;
  if (need <= enc->reloc_cap) return true;
  cap = enc->reloc_cap != 0 ? enc->reloc_cap : 8;
  while (cap < need) {
    if (cap > SIZE_MAX / 2 || cap > SIZE_MAX / sizeof *p) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  if (cap > SIZE_MAX / sizeof *p)
    return enc_fail(enc, "relocation table size overflow");
  p = realloc(enc->relocs, cap * sizeof *p);
  if (p == NULL) return enc_fail(enc, "out of memory");
  enc->relocs = p;
  enc->reloc_cap = cap;
  return true;
}

static bool reserve_fixups(X86Encoder *enc, size_t extra) {
  size_t need;
  size_t cap;
  FixupEntry *p;
  if (extra > SIZE_MAX - enc->fixup_len)
    return enc_fail(enc, "fixup table size overflow");
  need = enc->fixup_len + extra;
  if (need <= enc->fixup_cap) return true;
  cap = enc->fixup_cap != 0 ? enc->fixup_cap : 8;
  while (cap < need) {
    if (cap > SIZE_MAX / 2 || cap > SIZE_MAX / sizeof *p) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  if (cap > SIZE_MAX / sizeof *p)
    return enc_fail(enc, "fixup table size overflow");
  p = realloc(enc->fixups, cap * sizeof *p);
  if (p == NULL) return enc_fail(enc, "out of memory");
  enc->fixups = p;
  enc->fixup_cap = cap;
  return true;
}

static bool reserve_labels(X86Encoder *enc, size_t extra) {
  size_t need;
  size_t cap;
  LabelEntry *p;
  if (extra > SIZE_MAX - enc->label_len)
    return enc_fail(enc, "label table size overflow");
  need = enc->label_len + extra;
  if (need <= enc->label_cap) return true;
  cap = enc->label_cap != 0 ? enc->label_cap : 8;
  while (cap < need) {
    if (cap > SIZE_MAX / 2 || cap > SIZE_MAX / sizeof *p) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  if (cap > SIZE_MAX / sizeof *p)
    return enc_fail(enc, "label table size overflow");
  p = realloc(enc->labels, cap * sizeof *p);
  if (p == NULL) return enc_fail(enc, "out of memory");
  enc->labels = p;
  enc->label_cap = cap;
  return true;
}

static void emit_byte(Emit *e, uint8_t value) {
  if (e->b.len < sizeof e->b.bytes)
    e->b.bytes[e->b.len++] = value;
  else
    e->overflow = true;
}

static void emit_imm_bytes(Emit *e, const X86Imm *imm, int nbytes) {
  int i;
  for (i = 0; i < nbytes; i++)
    emit_byte(e, (uint8_t)(imm->value >> (8 * i)));
}

static void emit_rex(Emit *e, bool w, bool r, bool x, bool b, bool force) {
  uint8_t rex = (uint8_t)(0x40u | (w ? 8u : 0u) | (r ? 4u : 0u) |
                          (x ? 2u : 0u) | (b ? 1u : 0u));
  if (rex != 0x40u || force) emit_byte(e, rex);
}

static void emit_rm(Emit *e, const RmPlan *p) {
  emit_byte(e, p->modrm);
  if (p->has_sib) emit_byte(e, p->sib);
  if (p->disp_size == 1) {
    emit_byte(e, (uint8_t)p->disp);
  } else if (p->disp_size == 4) {
    if (p->symbolic) {
      int i;
      e->b.has_reloc = true;
      e->b.reloc_kind = p->reloc_kind;
      e->b.reloc_symbol = p->reloc_symbol;
      e->b.reloc_addend = p->reloc_addend;
      e->b.reloc_offset = e->b.len;
      for (i = 0; i < 4; i++) emit_byte(e, 0);
      e->b.reloc_field_end = e->b.len;
    } else {
      uint32_t v = (uint32_t)p->disp;
      emit_byte(e, (uint8_t)(v & 0xFFu));
      emit_byte(e, (uint8_t)((v >> 8) & 0xFFu));
      emit_byte(e, (uint8_t)((v >> 16) & 0xFFu));
      emit_byte(e, (uint8_t)((v >> 24) & 0xFFu));
    }
  }
}

static void emit_mrm_op(Emit *e, uint8_t legacy, bool rex_w,
                        const RmPlan *p, const uint8_t *opcode, size_t n) {
  size_t i;
  if (p->seg_prefix != 0) emit_byte(e, p->seg_prefix);
  if (legacy != 0) emit_byte(e, legacy);
  emit_rex(e, rex_w, p->rex_r, p->rex_x, p->rex_b, p->force_rex);
  for (i = 0; i < n; i++) emit_byte(e, opcode[i]);
  emit_rm(e, p);
}

static void emit_width_mrm(Emit *e, X86Width w, const RmPlan *p,
                           const uint8_t *opcode, size_t n) {
  emit_mrm_op(e, w == X86_WIDTH_16 ? 0x66 : 0, w == X86_WIDTH_64, p, opcode,
              n);
}

static void emit_fixup32_field(Emit *e, const char *label) {
  int i;
  e->b.has_fixup = true;
  e->b.fixup_label = label;
  e->b.fixup_offset = e->b.len;
  for (i = 0; i < 4; i++) emit_byte(e, 0);
}

static void emit_reloc32_field(Emit *e, const char *symbol, int64_t addend) {
  int i;
  e->b.has_reloc = true;
  e->b.reloc_kind = X86_RELOC_PCREL32;
  e->b.reloc_symbol = symbol;
  e->b.reloc_addend = addend;
  e->b.reloc_offset = e->b.len;
  for (i = 0; i < 4; i++) emit_byte(e, 0);
  e->b.reloc_field_end = e->b.len;
}

static void emit_reloc64_field(Emit *e, const char *symbol, int64_t addend) {
  int i;
  e->b.has_reloc = true;
  e->b.reloc_kind = X86_RELOC_ABSOLUTE64;
  e->b.reloc_symbol = symbol;
  e->b.reloc_addend = addend;
  e->b.reloc_offset = e->b.len;
  for (i = 0; i < 8; i++) emit_byte(e, 0);
  e->b.reloc_field_end = e->b.len;
}

static bool valid_width(X86Width w) {
  return w == X86_WIDTH_8 || w == X86_WIDTH_16 || w == X86_WIDTH_32 ||
         w == X86_WIDTH_64;
}

static bool is_gpr(X86Reg r) {
  return (int)r >= (int)X86_REG_RAX && (int)r <= (int)X86_REG_R15;
}

static bool is_xmm(X86Reg r) {
  return (int)r >= (int)X86_REG_XMM0 && (int)r <= (int)X86_REG_XMM15;
}

static unsigned gpr_code(X86Reg r) { return (unsigned)r; }

static unsigned xmm_code(X86Reg r) {
  return (unsigned)((int)r - (int)X86_REG_XMM0);
}

static bool is_none(const X86Op *op) { return op->kind == X86_OPK_NONE; }

static bool is_memlike(const X86Op *op) {
  return op->kind == X86_OPK_MEM || op->kind == X86_OPK_RIP_SYM ||
         op->kind == X86_OPK_TPOFF_SYM;
}

static bool imm_in_s8(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= -128 && v <= 127;
  }
  return imm->value <= 127u;
}

static bool imm_in_s32(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= (-2147483647LL - 1) && v <= 2147483647LL;
  }
  return imm->value <= 2147483647ULL;
}

static bool imm_in_raw8(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= -128 && v <= 127;
  }
  return imm->value <= 255u;
}

static bool imm_in_raw16(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= -32768 && v <= 32767;
  }
  return imm->value <= 65535u;
}

static bool imm_in_raw32(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= (-2147483647LL - 1) && v <= 2147483647LL;
  }
  return imm->value <= 4294967295ULL;
}

static bool imm_in_u8(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= 0 && v <= 255;
  }
  return imm->value <= 255u;
}

static bool imm_in_u16(const X86Imm *imm) {
  if (imm->is_signed) {
    int64_t v = (int64_t)imm->value;
    return v >= 0 && v <= 65535;
  }
  return imm->value <= 65535u;
}

static bool valid_cc(X86CC cc) { return (unsigned)cc <= 15u; }

static bool plan_rm(X86Encoder *enc, const X86Op *op, unsigned reg_field,
                    bool reg_is_8bit, RmPlan *out) {
  memset(out, 0, sizeof *out);
  if (reg_field > 15) return enc_fail(enc, "invalid ModRM register field");
  out->rex_r = (reg_field & 8u) != 0;
  if (reg_is_8bit && reg_field >= 4 && reg_field <= 7)
    out->force_rex = true;

  if (op->kind == X86_OPK_REG) {
    unsigned code;
    if (is_gpr(op->u.reg)) {
      code = gpr_code(op->u.reg);
      if (op->width == X86_WIDTH_8 && code >= 4 && code <= 7)
        out->force_rex = true;
    } else if (is_xmm(op->u.reg)) {
      code = xmm_code(op->u.reg);
    } else {
      return enc_fail(enc, "invalid register operand");
    }
    out->rex_b = (code & 8u) != 0;
    out->modrm =
        (uint8_t)(0xC0u | ((reg_field & 7u) << 3) | (code & 7u));
    return true;
  }

  if (op->kind == X86_OPK_MEM) {
    const X86Mem *m = &op->u.mem;
    bool has_base = m->base != X86_REG_NONE;
    bool has_index = m->index != X86_REG_NONE;
    unsigned base_code = 0;
    unsigned index_code = 0;
    bool has_sib;
    uint8_t mod;
    uint8_t rm;
    if (m->seg == X86_SEG_FS)
      out->seg_prefix = 0x64u;
    else if (m->seg != X86_SEG_NONE)
      return enc_fail(enc, "unsupported segment override");
    if (has_base) {
      if (!is_gpr(m->base))
        return enc_fail(enc, "memory base must be a GPR");
      base_code = gpr_code(m->base);
    }
    if (has_index) {
      if (!is_gpr(m->index))
        return enc_fail(enc, "memory index must be a GPR");
      if (m->index == X86_REG_RSP)
        return enc_fail(enc, "rsp cannot be an index register");
      if (m->scale != 1 && m->scale != 2 && m->scale != 4 && m->scale != 8)
        return enc_fail(enc, "memory scale must be 1, 2, 4 or 8");
      index_code = gpr_code(m->index);
    } else if (m->scale != 0 && m->scale != 1) {
      return enc_fail(enc, "memory scale without index must be 0 or 1");
    }
    out->rex_b = has_base && (base_code & 8u) != 0;
    out->rex_x = has_index && (index_code & 8u) != 0;
    if (!has_base) {
      mod = 0;
      out->disp_size = 4;
      out->disp = m->disp;
    } else if (m->disp == 0 && (base_code & 7u) != 5u) {
      mod = 0;
      out->disp_size = 0;
    } else if (m->disp >= -128 && m->disp <= 127) {
      mod = 1;
      out->disp_size = 1;
      out->disp = m->disp;
    } else {
      mod = 2;
      out->disp_size = 4;
      out->disp = m->disp;
    }
    has_sib = has_index || !has_base ||
              (has_base && (base_code & 7u) == 4u);
    if (has_sib) {
      unsigned scale_bits = 0;
      unsigned index_bits;
      unsigned base_bits;
      if (has_index) {
        if (m->scale == 2) scale_bits = 1;
        else if (m->scale == 4) scale_bits = 2;
        else if (m->scale == 8) scale_bits = 3;
      }
      index_bits = has_index ? (index_code & 7u) : 4u;
      base_bits = has_base ? (base_code & 7u) : 5u;
      out->sib =
          (uint8_t)((scale_bits << 6) | (index_bits << 3) | base_bits);
      rm = 4;
      out->has_sib = true;
    } else {
      rm = (uint8_t)(base_code & 7u);
    }
    out->modrm = (uint8_t)((mod << 6) | ((reg_field & 7u) << 3) | rm);
    return true;
  }

  if (op->kind == X86_OPK_RIP_SYM) {
    if (op->u.sym.name == NULL || op->u.sym.name[0] == '\0')
      return enc_fail(enc, "RIP-relative symbol name is empty");
    out->modrm = (uint8_t)(((reg_field & 7u) << 3) | 5u);
    out->disp_size = 4;
    out->symbolic = true;
    out->reloc_kind = X86_RELOC_PCREL32;
    out->reloc_symbol = op->u.sym.name;
    out->reloc_addend = op->u.sym.addend;
    return true;
  }

  if (op->kind == X86_OPK_TPOFF_SYM) {
    unsigned base_code;
    if (op->u.sym.name == NULL || op->u.sym.name[0] == '\0')
      return enc_fail(enc, "TPOFF symbol name is empty");
    if (!is_gpr(op->u.sym.base))
      return enc_fail(enc, "TPOFF symbol requires a GPR base");
    base_code = gpr_code(op->u.sym.base);
    out->rex_b = (base_code & 8u) != 0;
    out->disp_size = 4;
    if ((base_code & 7u) == 4u) {
      out->has_sib = true;
      out->sib = (uint8_t)((4u << 3) | (base_code & 7u));
      out->modrm = (uint8_t)((2u << 6) | ((reg_field & 7u) << 3) | 4u);
    } else {
      out->modrm = (uint8_t)((2u << 6) | ((reg_field & 7u) << 3) |
                             (base_code & 7u));
    }
    out->symbolic = true;
    out->reloc_kind = X86_RELOC_TPOFFSET32;
    out->reloc_symbol = op->u.sym.name;
    out->reloc_addend = op->u.sym.addend;
    return true;
  }

  return enc_fail(enc, "operand is not a register or memory operand");
}

static bool require_no_extra(X86Encoder *enc, const X86Inst *inst,
                             const char *name) {
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "%s takes only its destination operand", name);
  return true;
}

static bool encode_mov(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  if (!is_none(&inst->src2))
    return enc_fail(enc, "MOV takes two operands");

  if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) {
    X86Width w = dst->width;
    unsigned dc = gpr_code(dst->u.reg);
    if (!valid_width(w))
      return enc_fail(enc, "MOV destination has invalid width");
    if (src->kind == X86_OPK_REG && is_gpr(src->u.reg)) {
      RmPlan p;
      uint8_t op;
      if (src->width != w)
        return enc_fail(enc, "MOV operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
      op = w == X86_WIDTH_8 ? 0x88 : 0x89;
      emit_width_mrm(e, w, &p, &op, 1);
      return true;
    }
    if (is_memlike(src)) {
      RmPlan p;
      uint8_t op;
      if (src->width != w)
        return enc_fail(enc, "MOV operand width mismatch");
      if (!plan_rm(enc, src, dc, w == X86_WIDTH_8, &p)) return false;
      op = w == X86_WIDTH_8 ? 0x8A : 0x8B;
      emit_width_mrm(e, w, &p, &op, 1);
      return true;
    }
    if (src->kind == X86_OPK_IMM) {
      bool ok;
      int imm_bytes;
      if (w == X86_WIDTH_8) {
        ok = imm_in_raw8(&src->u.imm);
        imm_bytes = 1;
      } else if (w == X86_WIDTH_16) {
        ok = imm_in_raw16(&src->u.imm);
        imm_bytes = 2;
      } else if (w == X86_WIDTH_32) {
        ok = imm_in_raw32(&src->u.imm);
        imm_bytes = 4;
      } else {
        ok = true;
        imm_bytes = 8;
      }
      if (!ok)
        return enc_fail(enc, "MOV immediate out of range for operand width");
      if (w == X86_WIDTH_16) emit_byte(e, 0x66);
      emit_rex(e, w == X86_WIDTH_64, false, false, (dc & 8u) != 0,
               w == X86_WIDTH_8 && dc >= 4 && dc <= 7);
      emit_byte(e, (uint8_t)((w == X86_WIDTH_8 ? 0xB0u : 0xB8u) + (dc & 7u)));
      emit_imm_bytes(e, &src->u.imm, imm_bytes);
      return true;
    }
    if (src->kind == X86_OPK_SYMBOL) {
      if (w != X86_WIDTH_64)
        return enc_fail(enc,
                        "absolute symbol MOV requires a 64-bit destination");
      if (src->u.sym.name == NULL || src->u.sym.name[0] == '\0')
        return enc_fail(enc, "symbol name is empty");
      emit_rex(e, true, false, false, (dc & 8u) != 0, false);
      emit_byte(e, (uint8_t)(0xB8u + (dc & 7u)));
      emit_reloc64_field(e, src->u.sym.name, src->u.sym.addend);
      return true;
    }
    return enc_fail(enc, "unsupported MOV source for register destination");
  }

  if (is_memlike(dst)) {
    X86Width w = dst->width;
    if (!valid_width(w))
      return enc_fail(enc, "MOV destination has invalid width");
    if (src->kind == X86_OPK_REG && is_gpr(src->u.reg)) {
      RmPlan p;
      uint8_t op;
      if (src->width != w)
        return enc_fail(enc, "MOV operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
      op = w == X86_WIDTH_8 ? 0x88 : 0x89;
      emit_width_mrm(e, w, &p, &op, 1);
      return true;
    }
    if (src->kind == X86_OPK_IMM) {
      bool ok;
      int imm_bytes;
      RmPlan p;
      uint8_t op;
      if (w == X86_WIDTH_8) {
        ok = imm_in_raw8(&src->u.imm);
        imm_bytes = 1;
      } else if (w == X86_WIDTH_16) {
        ok = imm_in_raw16(&src->u.imm);
        imm_bytes = 2;
      } else if (w == X86_WIDTH_32) {
        ok = imm_in_raw32(&src->u.imm);
        imm_bytes = 4;
      } else {
        ok = imm_in_s32(&src->u.imm);
        imm_bytes = 4;
      }
      if (!ok)
        return enc_fail(enc,
                        w == X86_WIDTH_64
                            ? "MOV qword memory immediate must fit "
                              "sign-extended imm32"
                            : "MOV immediate out of range for operand width");
      if (!plan_rm(enc, dst, 0, false, &p)) return false;
      op = w == X86_WIDTH_8 ? 0xC6 : 0xC7;
      emit_width_mrm(e, w, &p, &op, 1);
      emit_imm_bytes(e, &src->u.imm, imm_bytes);
      return true;
    }
    return enc_fail(enc, "unsupported MOV source for memory destination");
  }

  return enc_fail(enc, "unsupported MOV destination");
}

static bool encode_movx(X86Encoder *enc, const X86Inst *inst, Emit *e,
                        bool sign_extend) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  X86Width dw;
  X86Width sw;
  RmPlan p;
  uint8_t op[2];
  size_t nop;

  if (!is_none(&inst->src2))
    return enc_fail(enc, "MOVZX/MOVSX takes two operands");
  if (dst->kind != X86_OPK_REG || !is_gpr(dst->u.reg))
    return enc_fail(enc, "MOVZX/MOVSX destination must be a GPR");
  dw = dst->width;
  if (dw != X86_WIDTH_16 && dw != X86_WIDTH_32 && dw != X86_WIDTH_64)
    return enc_fail(enc, "MOVZX/MOVSX destination width must be 16, 32 or 64");
  if (src->kind == X86_OPK_REG) {
    if (!is_gpr(src->u.reg))
      return enc_fail(enc, "MOVZX/MOVSX source must be a GPR or memory");
  } else if (!is_memlike(src)) {
    return enc_fail(enc, "MOVZX/MOVSX source must be a GPR or memory");
  }
  sw = src->width;
  if (sw != X86_WIDTH_8 && sw != X86_WIDTH_16 && sw != X86_WIDTH_32)
    return enc_fail(enc, "MOVZX/MOVSX source width must be 8, 16 or 32");

  if (!sign_extend) {
    if (sw == X86_WIDTH_32 || (int)dw <= (int)sw)
      return enc_fail(enc, "invalid MOVZX operand width combination");
  } else if (sw == X86_WIDTH_32) {
    if (dw != X86_WIDTH_64)
      return enc_fail(enc, "MOVSXD (source width 32) requires 64-bit dst");
  } else if ((int)dw <= (int)sw) {
    return enc_fail(enc, "invalid MOVSX operand width combination");
  }

  if (!plan_rm(enc, src, gpr_code(dst->u.reg), false, &p)) return false;
  if (!sign_extend) {
    op[0] = 0x0F;
    op[1] = sw == X86_WIDTH_8 ? 0xB6 : 0xB7;
    nop = 2;
  } else if (sw == X86_WIDTH_32) {
    op[0] = 0x63;
    nop = 1;
  } else {
    op[0] = 0x0F;
    op[1] = sw == X86_WIDTH_8 ? 0xBE : 0xBF;
    nop = 2;
  }
  emit_mrm_op(e, dw == X86_WIDTH_16 ? 0x66 : 0, dw == X86_WIDTH_64, &p, op,
              nop);
  return true;
}

static bool encode_lea(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  RmPlan p;
  uint8_t op = 0x8D;
  if (!is_none(&inst->src2))
    return enc_fail(enc, "LEA takes two operands");
  if (dst->kind != X86_OPK_REG || !is_gpr(dst->u.reg))
    return enc_fail(enc, "LEA destination must be a GPR");
  if (dst->width != X86_WIDTH_16 && dst->width != X86_WIDTH_32 &&
      dst->width != X86_WIDTH_64)
    return enc_fail(enc, "LEA destination width must be 16, 32 or 64");
  if (!is_memlike(src))
    return enc_fail(enc, "LEA source must be a memory operand");
  if (!plan_rm(enc, src, gpr_code(dst->u.reg), false, &p)) return false;
  emit_mrm_op(e, dst->width == X86_WIDTH_16 ? 0x66 : 0,
              dst->width == X86_WIDTH_64, &p, &op, 1);
  return true;
}

static bool encode_alu(X86Encoder *enc, const X86Inst *inst, Emit *e,
                       uint8_t base, uint8_t digit) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;

  if (!is_none(&inst->src2))
    return enc_fail(enc, "ALU instruction takes two operands");

  if (src->kind == X86_OPK_IMM) {
    X86Width w = dst->width;
    RmPlan p;
    uint8_t op;
    int imm_bytes;
    if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
          is_memlike(dst)))
      return enc_fail(enc, "ALU immediate destination must be GPR or memory");
    if (!valid_width(w))
      return enc_fail(enc, "ALU operand has invalid width");
    if (!plan_rm(enc, dst, digit, false, &p)) return false;
    if (w == X86_WIDTH_8) {
      if (!imm_in_raw8(&src->u.imm))
        return enc_fail(enc, "8-bit ALU immediate out of range");
      op = 0x80;
      imm_bytes = 1;
    } else if (imm_in_s8(&src->u.imm)) {
      op = 0x83;
      imm_bytes = 1;
    } else if (w == X86_WIDTH_16) {
      if (!imm_in_raw16(&src->u.imm))
        return enc_fail(enc, "16-bit ALU immediate out of range");
      op = 0x81;
      imm_bytes = 2;
    } else if (w == X86_WIDTH_32) {
      if (!imm_in_raw32(&src->u.imm))
        return enc_fail(enc, "32-bit ALU immediate out of range");
      op = 0x81;
      imm_bytes = 4;
    } else {
      if (!imm_in_s32(&src->u.imm))
        return enc_fail(enc,
                        "64-bit ALU immediate must fit sign-extended imm32");
      op = 0x81;
      imm_bytes = 4;
    }
    emit_width_mrm(e, w, &p, &op, 1);
    emit_imm_bytes(e, &src->u.imm, imm_bytes);
    return true;
  }

  if (src->kind == X86_OPK_REG && is_gpr(src->u.reg)) {
    X86Width w = src->width;
    RmPlan p;
    uint8_t op;
    if (!valid_width(w))
      return enc_fail(enc, "ALU source has invalid width");
    if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) {
      if (dst->width != w)
        return enc_fail(enc, "ALU operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
      op = (uint8_t)(base + (w == X86_WIDTH_8 ? 0 : 1));
      emit_width_mrm(e, w, &p, &op, 1);
      return true;
    }
    if (is_memlike(dst)) {
      if (dst->width != w)
        return enc_fail(enc, "ALU operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
      op = (uint8_t)(base + (w == X86_WIDTH_8 ? 0 : 1));
      emit_width_mrm(e, w, &p, &op, 1);
      return true;
    }
    return enc_fail(enc, "ALU destination must be GPR or memory");
  }

  if (is_memlike(src)) {
    X86Width w = src->width;
    RmPlan p;
    uint8_t op;
    if (!(dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)))
      return enc_fail(enc, "ALU memory source requires a GPR destination");
    if (!valid_width(w))
      return enc_fail(enc, "ALU source has invalid width");
    if (dst->width != w)
      return enc_fail(enc, "ALU operand width mismatch");
    if (!plan_rm(enc, src, gpr_code(dst->u.reg), w == X86_WIDTH_8, &p))
      return false;
    op = (uint8_t)(base + (w == X86_WIDTH_8 ? 2 : 3));
    emit_width_mrm(e, w, &p, &op, 1);
    return true;
  }

  return enc_fail(enc, "unsupported ALU operand combination");
}

static bool encode_test(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;

  if (!is_none(&inst->src2))
    return enc_fail(enc, "TEST takes two operands");

  if (src->kind == X86_OPK_IMM) {
    X86Width w = dst->width;
    RmPlan p;
    uint8_t op;
    bool ok;
    int imm_bytes;
    if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
          is_memlike(dst)))
      return enc_fail(enc, "TEST immediate destination must be GPR or memory");
    if (!valid_width(w))
      return enc_fail(enc, "TEST operand has invalid width");
    if (w == X86_WIDTH_8) {
      ok = imm_in_raw8(&src->u.imm);
      imm_bytes = 1;
    } else if (w == X86_WIDTH_16) {
      ok = imm_in_raw16(&src->u.imm);
      imm_bytes = 2;
    } else if (w == X86_WIDTH_32) {
      ok = imm_in_raw32(&src->u.imm);
      imm_bytes = 4;
    } else {
      ok = imm_in_s32(&src->u.imm);
      imm_bytes = 4;
    }
    if (!ok)
      return enc_fail(enc,
                      w == X86_WIDTH_64
                          ? "64-bit TEST immediate must fit sign-extended imm32"
                          : "TEST immediate out of range for operand width");
    if (!plan_rm(enc, dst, 0, false, &p)) return false;
    op = w == X86_WIDTH_8 ? 0xF6 : 0xF7;
    emit_width_mrm(e, w, &p, &op, 1);
    emit_imm_bytes(e, &src->u.imm, imm_bytes);
    return true;
  }

  if (src->kind == X86_OPK_REG && is_gpr(src->u.reg)) {
    X86Width w = src->width;
    RmPlan p;
    uint8_t op;
    if (!valid_width(w))
      return enc_fail(enc, "TEST source has invalid width");
    if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) {
      if (dst->width != w)
        return enc_fail(enc, "TEST operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
    } else if (is_memlike(dst)) {
      if (dst->width != w)
        return enc_fail(enc, "TEST operand width mismatch");
      if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
        return false;
    } else {
      return enc_fail(enc, "TEST destination must be GPR or memory");
    }
    op = w == X86_WIDTH_8 ? 0x84 : 0x85;
    emit_width_mrm(e, w, &p, &op, 1);
    return true;
  }

  if (is_memlike(src)) {
    X86Width w = src->width;
    RmPlan p;
    uint8_t op;
    if (!(dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)))
      return enc_fail(enc, "TEST memory source requires a GPR destination");
    if (!valid_width(w))
      return enc_fail(enc, "TEST source has invalid width");
    if (dst->width != w)
      return enc_fail(enc, "TEST operand width mismatch");
    if (!plan_rm(enc, src, gpr_code(dst->u.reg), w == X86_WIDTH_8, &p))
      return false;
    op = w == X86_WIDTH_8 ? 0x84 : 0x85;
    emit_width_mrm(e, w, &p, &op, 1);
    return true;
  }

  return enc_fail(enc, "unsupported TEST operand combination");
}

static bool encode_imul_imm(X86Encoder *enc, Emit *e, X86Width w,
                            const X86Imm *imm, const RmPlan *p) {
  uint8_t op;
  int imm_bytes;
  if (imm_in_s8(imm)) {
    op = 0x6B;
    imm_bytes = 1;
  } else if (w == X86_WIDTH_16) {
    if (!imm_in_raw16(imm))
      return enc_fail(enc, "16-bit IMUL immediate out of range");
    op = 0x69;
    imm_bytes = 2;
  } else if (w == X86_WIDTH_32) {
    if (!imm_in_raw32(imm))
      return enc_fail(enc, "32-bit IMUL immediate out of range");
    op = 0x69;
    imm_bytes = 4;
  } else {
    if (!imm_in_s32(imm))
      return enc_fail(enc, "64-bit IMUL immediate must fit sign-extended imm32");
    op = 0x69;
    imm_bytes = 4;
  }
  emit_width_mrm(e, w, p, &op, 1);
  emit_imm_bytes(e, imm, imm_bytes);
  return true;
}

static bool encode_imul(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;

  if (!is_none(&inst->src2)) {
    X86Width w;
    RmPlan p;
    if (dst->kind != X86_OPK_REG || !is_gpr(dst->u.reg))
      return enc_fail(enc, "three-operand IMUL destination must be a GPR");
    w = dst->width;
    if (w != X86_WIDTH_16 && w != X86_WIDTH_32 && w != X86_WIDTH_64)
      return enc_fail(enc, "IMUL operand width must be 16, 32 or 64");
    if (inst->src2.kind != X86_OPK_IMM)
      return enc_fail(enc, "third IMUL operand must be an immediate");
    if (src->kind == X86_OPK_REG) {
      if (!is_gpr(src->u.reg))
        return enc_fail(enc, "IMUL source must be a GPR or memory");
    } else if (!is_memlike(src)) {
      return enc_fail(enc, "IMUL source must be a GPR or memory");
    }
    if (src->width != w)
      return enc_fail(enc, "IMUL operand width mismatch");
    if (!plan_rm(enc, src, gpr_code(dst->u.reg), false, &p)) return false;
    return encode_imul_imm(enc, e, w, &inst->src2.u.imm, &p);
  }

  if (!is_none(src)) {
    X86Width w;
    if (dst->kind != X86_OPK_REG || !is_gpr(dst->u.reg))
      return enc_fail(enc, "two-operand IMUL destination must be a GPR");
    w = dst->width;
    if (w != X86_WIDTH_16 && w != X86_WIDTH_32 && w != X86_WIDTH_64)
      return enc_fail(enc, "IMUL operand width must be 16, 32 or 64");
    if (src->kind == X86_OPK_IMM) {
      RmPlan p;
      if (!plan_rm(enc, dst, gpr_code(dst->u.reg), false, &p)) return false;
      return encode_imul_imm(enc, e, w, &src->u.imm, &p);
    }
    if (src->kind == X86_OPK_REG) {
      if (!is_gpr(src->u.reg))
        return enc_fail(enc, "IMUL source must be a GPR or memory");
    } else if (!is_memlike(src)) {
      return enc_fail(enc, "IMUL source must be a GPR or memory");
    }
    if (src->width != w)
      return enc_fail(enc, "IMUL operand width mismatch");
    {
      RmPlan p;
      uint8_t op[2] = {0x0F, 0xAF};
      if (!plan_rm(enc, src, gpr_code(dst->u.reg), false, &p)) return false;
      emit_width_mrm(e, w, &p, op, 2);
    }
    return true;
  }

  {
    X86Width w = dst->width;
    RmPlan p;
    uint8_t op;
    if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
          is_memlike(dst)))
      return enc_fail(enc, "one-operand IMUL destination must be GPR or memory");
    if (!valid_width(w))
      return enc_fail(enc, "IMUL operand has invalid width");
    if (!plan_rm(enc, dst, 5, false, &p)) return false;
    op = w == X86_WIDTH_8 ? 0xF6 : 0xF7;
    emit_width_mrm(e, w, &p, &op, 1);
    return true;
  }
}

static bool encode_group_ext(X86Encoder *enc, const X86Op *dst, unsigned ext,
                             uint8_t op8, uint8_t opn, const char *name,
                             Emit *e) {
  X86Width w = dst->width;
  RmPlan p;
  uint8_t op;
  if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
        is_memlike(dst)))
    return enc_fail(enc, "%s operand must be GPR or memory", name);
  if (!valid_width(w))
    return enc_fail(enc, "%s operand has invalid width", name);
  if (!plan_rm(enc, dst, ext, false, &p)) return false;
  op = w == X86_WIDTH_8 ? op8 : opn;
  emit_width_mrm(e, w, &p, &op, 1);
  return true;
}

static bool encode_group3(X86Encoder *enc, const X86Inst *inst, Emit *e,
                          unsigned ext, const char *name) {
  if (!require_no_extra(enc, inst, name)) return false;
  return encode_group_ext(enc, &inst->dst, ext, 0xF6, 0xF7, name, e);
}

static bool encode_shift(X86Encoder *enc, const X86Inst *inst, Emit *e,
                         unsigned ext, const char *name) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  X86Width w = dst->width;
  RmPlan p;
  uint8_t op;
  if (!is_none(&inst->src2))
    return enc_fail(enc, "%s takes two operands", name);
  if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
        is_memlike(dst)))
    return enc_fail(enc, "%s destination must be GPR or memory", name);
  if (!valid_width(w))
    return enc_fail(enc, "%s destination has invalid width", name);

  if (src->kind == X86_OPK_REG) {
    if (!is_gpr(src->u.reg) || src->u.reg != X86_REG_RCX ||
        src->width != X86_WIDTH_8)
      return enc_fail(enc, "%s count register must be cl (RCX width 8)", name);
    if (!plan_rm(enc, dst, ext, false, &p)) return false;
    op = w == X86_WIDTH_8 ? 0xD2 : 0xD3;
    emit_width_mrm(e, w, &p, &op, 1);
    return true;
  }
  if (src->kind == X86_OPK_IMM) {
    if (!imm_in_u8(&src->u.imm))
      return enc_fail(enc, "%s immediate count must be 0..255", name);
    if (!plan_rm(enc, dst, ext, false, &p)) return false;
    op = w == X86_WIDTH_8 ? 0xC0 : 0xC1;
    emit_width_mrm(e, w, &p, &op, 1);
    emit_byte(e, (uint8_t)src->u.imm.value);
    return true;
  }
  return enc_fail(enc, "%s count must be an immediate or cl", name);
}

static bool encode_setcc(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  RmPlan p;
  uint8_t op[2];
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "SETCC takes one destination operand");
  if (!valid_cc(inst->cc)) return enc_fail(enc, "invalid condition code");
  if (!((dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) ||
        is_memlike(dst)))
    return enc_fail(enc, "SETCC destination must be GPR or memory");
  if (dst->width != X86_WIDTH_8)
    return enc_fail(enc, "SETCC destination width must be 8");
  if (!plan_rm(enc, dst, 0, false, &p)) return false;
  op[0] = 0x0F;
  op[1] = (uint8_t)(0x90u + (unsigned)inst->cc);
  emit_mrm_op(e, 0, false, &p, op, 2);
  return true;
}

static bool emit_branch_target(X86Encoder *enc, Emit *e, const X86Op *target,
                               const uint8_t *opcode, size_t opcode_len,
                               bool allow_indirect, unsigned ext) {
  if (target->kind == X86_OPK_LABEL) {
    size_t i;
    if (target->u.sym.name == NULL || target->u.sym.name[0] == '\0')
      return enc_fail(enc, "label name is empty");
    for (i = 0; i < opcode_len; i++) emit_byte(e, opcode[i]);
    emit_fixup32_field(e, target->u.sym.name);
    return true;
  }
  if (target->kind == X86_OPK_SYMBOL) {
    size_t i;
    if (target->u.sym.name == NULL || target->u.sym.name[0] == '\0')
      return enc_fail(enc, "symbol name is empty");
    for (i = 0; i < opcode_len; i++) emit_byte(e, opcode[i]);
    emit_reloc32_field(e, target->u.sym.name, target->u.sym.addend);
    return true;
  }
  if (allow_indirect &&
      ((target->kind == X86_OPK_REG && is_gpr(target->u.reg)) ||
       is_memlike(target))) {
    RmPlan p;
    uint8_t op = 0xFF;
    if (target->width != X86_WIDTH_64)
      return enc_fail(enc, "indirect branch target width must be 64");
    if (!plan_rm(enc, target, ext, false, &p)) return false;
    emit_mrm_op(e, 0, false, &p, &op, 1);
    return true;
  }
  return enc_fail(enc, "invalid branch target");
}

static bool encode_jmp_call(X86Encoder *enc, const X86Inst *inst, Emit *e,
                            bool is_call) {
  uint8_t op = is_call ? 0xE8 : 0xE9;
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "%s takes one target operand", is_call ? "CALL" : "JMP");
  return emit_branch_target(enc, e, &inst->dst, &op, 1, true,
                            is_call ? 2u : 4u);
}

static bool encode_jcc(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  uint8_t op[2];
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "JCC takes one target operand");
  if (!valid_cc(inst->cc)) return enc_fail(enc, "invalid condition code");
  op[0] = 0x0F;
  op[1] = (uint8_t)(0x80u + (unsigned)inst->cc);
  return emit_branch_target(enc, e, &inst->dst, op, 2, false, 0);
}

static bool encode_ret(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "RET takes at most one immediate operand");
  if (is_none(&inst->dst)) {
    emit_byte(e, 0xC3);
    return true;
  }
  if (inst->dst.kind == X86_OPK_IMM) {
    if (!imm_in_u16(&inst->dst.u.imm))
      return enc_fail(enc, "RET immediate must be 0..65535");
    emit_byte(e, 0xC2);
    emit_imm_bytes(e, &inst->dst.u.imm, 2);
    return true;
  }
  return enc_fail(enc, "unsupported RET operand");
}

static bool encode_push(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "PUSH takes one operand");
  if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) {
    unsigned rc = gpr_code(dst->u.reg);
    if (dst->width != X86_WIDTH_16 && dst->width != X86_WIDTH_64)
      return enc_fail(enc, "PUSH register width must be 16 or 64");
    if (dst->width == X86_WIDTH_16) emit_byte(e, 0x66);
    emit_rex(e, false, false, false, (rc & 8u) != 0, false);
    emit_byte(e, (uint8_t)(0x50u + (rc & 7u)));
    return true;
  }
  if (is_memlike(dst)) {
    RmPlan p;
    uint8_t op = 0xFF;
    if (dst->width != X86_WIDTH_16 && dst->width != X86_WIDTH_64)
      return enc_fail(enc, "PUSH memory width must be 16 or 64");
    if (!plan_rm(enc, dst, 6, false, &p)) return false;
    emit_mrm_op(e, dst->width == X86_WIDTH_16 ? 0x66 : 0, false, &p, &op, 1);
    return true;
  }
  if (dst->kind == X86_OPK_IMM) {
    if (imm_in_s8(&dst->u.imm)) {
      emit_byte(e, 0x6A);
      emit_imm_bytes(e, &dst->u.imm, 1);
      return true;
    }
    if (imm_in_s32(&dst->u.imm)) {
      emit_byte(e, 0x68);
      emit_imm_bytes(e, &dst->u.imm, 4);
      return true;
    }
    return enc_fail(enc, "PUSH immediate must fit signed 32-bit range");
  }
  return enc_fail(enc, "unsupported PUSH operand");
}

static bool encode_pop(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  if (!is_none(&inst->src) || !is_none(&inst->src2))
    return enc_fail(enc, "POP takes one operand");
  if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg)) {
    unsigned rc = gpr_code(dst->u.reg);
    if (dst->width != X86_WIDTH_16 && dst->width != X86_WIDTH_64)
      return enc_fail(enc, "POP register width must be 16 or 64");
    if (dst->width == X86_WIDTH_16) emit_byte(e, 0x66);
    emit_rex(e, false, false, false, (rc & 8u) != 0, false);
    emit_byte(e, (uint8_t)(0x58u + (rc & 7u)));
    return true;
  }
  if (is_memlike(dst)) {
    RmPlan p;
    uint8_t op = 0x8F;
    if (dst->width != X86_WIDTH_16 && dst->width != X86_WIDTH_64)
      return enc_fail(enc, "POP memory width must be 16 or 64");
    if (!plan_rm(enc, dst, 0, false, &p)) return false;
    emit_mrm_op(e, dst->width == X86_WIDTH_16 ? 0x66 : 0, false, &p, &op, 1);
    return true;
  }
  return enc_fail(enc, "unsupported POP operand");
}

static bool encode_xchg(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  X86Width w;
  RmPlan p;
  uint8_t op;

  if (!is_none(&inst->src2))
    return enc_fail(enc, "XCHG takes two operands");

  if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg) &&
      src->kind == X86_OPK_REG && is_gpr(src->u.reg)) {
    w = dst->width;
    if (!valid_width(w) || src->width != w)
      return enc_fail(enc, "XCHG operand width mismatch");
    if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
      return false;
  } else if (dst->kind == X86_OPK_REG && is_gpr(dst->u.reg) &&
             is_memlike(src)) {
    w = dst->width;
    if (!valid_width(w) || src->width != w)
      return enc_fail(enc, "XCHG operand width mismatch");
    if (!plan_rm(enc, src, gpr_code(dst->u.reg), w == X86_WIDTH_8, &p))
      return false;
  } else if (is_memlike(dst) && src->kind == X86_OPK_REG &&
             is_gpr(src->u.reg)) {
    w = src->width;
    if (!valid_width(w) || dst->width != w)
      return enc_fail(enc, "XCHG operand width mismatch");
    if (!plan_rm(enc, dst, gpr_code(src->u.reg), w == X86_WIDTH_8, &p))
      return false;
  } else {
    return enc_fail(enc, "unsupported XCHG operand combination");
  }

  op = w == X86_WIDTH_8 ? 0x86 : 0x87;
  emit_width_mrm(e, w, &p, &op, 1);
  return true;
}

static bool is_xmm_reg_width(const X86Op *op, X86Width w) {
  return op->kind == X86_OPK_REG && is_xmm(op->u.reg) && op->width == w;
}

static bool is_xmm_reg_scalar(const X86Op *op) {
  return op->kind == X86_OPK_REG && is_xmm(op->u.reg) &&
         (op->width == X86_WIDTH_32 || op->width == X86_WIDTH_64);
}

/* dst = XMM reg with width dst_w; src = XMM reg or memory with width src_w. */
static bool encode_sse_reg_mem(X86Encoder *enc, const X86Inst *inst, Emit *e,
                               uint8_t legacy, uint8_t opbyte,
                               X86Width dst_w, X86Width src_w,
                               const char *name) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;
  RmPlan p;
  uint8_t op[2] = {0x0F, opbyte};
  if (!is_none(&inst->src2))
    return enc_fail(enc, "%s takes two operands", name);
  if (!is_xmm_reg_width(dst, dst_w))
    return enc_fail(enc, "%s destination must be an XMM register with the "
                         "matching scalar width",
                    name);
  if (src->kind == X86_OPK_REG) {
    if (!is_xmm_reg_width(src, src_w))
      return enc_fail(enc, "%s source must be an XMM register or memory "
                           "with the matching scalar width",
                      name);
  } else if (!is_memlike(src) || src->width != src_w) {
    return enc_fail(enc, "%s source must be an XMM register or memory "
                         "with the matching scalar width",
                    name);
  }
  if (!plan_rm(enc, src, xmm_code(dst->u.reg), false, &p)) return false;
  emit_mrm_op(e, legacy, false, &p, op, 2);
  return true;
}

static bool encode_sse(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  const X86Op *dst = &inst->dst;
  const X86Op *src = &inst->src;

  switch (inst->op) {
  case X86_MOVSS:
  case X86_MOVSD: {
    bool single = inst->op == X86_MOVSS;
    X86Width w = single ? X86_WIDTH_32 : X86_WIDTH_64;
    uint8_t legacy = single ? 0xF3 : 0xF2;
    if (dst->kind == X86_OPK_REG) {
      return encode_sse_reg_mem(enc, inst, e, legacy, 0x10, w, w,
                                single ? "MOVSS" : "MOVSD");
    }
    if (is_memlike(dst)) {
      RmPlan p;
      uint8_t op[2] = {0x0F, 0x11};
      if (!is_none(&inst->src2))
        return enc_fail(enc, "MOVSS/MOVSD takes two operands");
      if (dst->width != w)
        return enc_fail(enc, "MOVSS/MOVSD memory width mismatch");
      if (!is_xmm_reg_width(src, w))
        return enc_fail(enc, "MOVSS/MOVSD store source must be an XMM "
                             "register with the matching scalar width");
      if (!plan_rm(enc, dst, xmm_code(src->u.reg), false, &p)) return false;
      emit_mrm_op(e, legacy, false, &p, op, 2);
      return true;
    }
    return enc_fail(enc, "unsupported MOVSS/MOVSD operand combination");
  }
  case X86_ADDSS:
    return encode_sse_reg_mem(enc, inst, e, 0xF3, 0x58, X86_WIDTH_32,
                              X86_WIDTH_32, "ADDSS");
  case X86_SUBSS:
    return encode_sse_reg_mem(enc, inst, e, 0xF3, 0x5C, X86_WIDTH_32,
                              X86_WIDTH_32, "SUBSS");
  case X86_MULSS:
    return encode_sse_reg_mem(enc, inst, e, 0xF3, 0x59, X86_WIDTH_32,
                              X86_WIDTH_32, "MULSS");
  case X86_DIVSS:
    return encode_sse_reg_mem(enc, inst, e, 0xF3, 0x5E, X86_WIDTH_32,
                              X86_WIDTH_32, "DIVSS");
  case X86_ADDSD:
    return encode_sse_reg_mem(enc, inst, e, 0xF2, 0x58, X86_WIDTH_64,
                              X86_WIDTH_64, "ADDSD");
  case X86_SUBSD:
    return encode_sse_reg_mem(enc, inst, e, 0xF2, 0x5C, X86_WIDTH_64,
                              X86_WIDTH_64, "SUBSD");
  case X86_MULSD:
    return encode_sse_reg_mem(enc, inst, e, 0xF2, 0x59, X86_WIDTH_64,
                              X86_WIDTH_64, "MULSD");
  case X86_DIVSD:
    return encode_sse_reg_mem(enc, inst, e, 0xF2, 0x5E, X86_WIDTH_64,
                              X86_WIDTH_64, "DIVSD");
  case X86_UCOMISS:
    return encode_sse_reg_mem(enc, inst, e, 0x00, 0x2E, X86_WIDTH_32,
                              X86_WIDTH_32, "UCOMISS");
  case X86_UCOMISD:
    return encode_sse_reg_mem(enc, inst, e, 0x66, 0x2E, X86_WIDTH_64,
                              X86_WIDTH_64, "UCOMISD");
  case X86_CVTSS2SD:
    return encode_sse_reg_mem(enc, inst, e, 0xF3, 0x5A, X86_WIDTH_64,
                              X86_WIDTH_32, "CVTSS2SD");
  case X86_CVTSD2SS:
    return encode_sse_reg_mem(enc, inst, e, 0xF2, 0x5A, X86_WIDTH_32,
                              X86_WIDTH_64, "CVTSD2SS");

  case X86_CVTSI2SS:
  case X86_CVTSI2SD: {
    bool single = inst->op == X86_CVTSI2SS;
    X86Width dst_w = single ? X86_WIDTH_32 : X86_WIDTH_64;
    uint8_t legacy = single ? 0xF3 : 0xF2;
    RmPlan p;
    uint8_t op[2] = {0x0F, 0x2A};
    if (!is_none(&inst->src2))
      return enc_fail(enc, "CVTSI2SS/SD takes two operands");
    if (!is_xmm_reg_width(dst, dst_w))
      return enc_fail(enc, "CVTSI2SS/SD destination must be an XMM register "
                           "with the matching scalar width");
    if (src->kind == X86_OPK_REG) {
      if (!is_gpr(src->u.reg))
        return enc_fail(enc, "CVTSI2SS/SD source must be a GPR or memory");
    } else if (!is_memlike(src)) {
      return enc_fail(enc, "CVTSI2SS/SD source must be a GPR or memory");
    }
    if (src->width != X86_WIDTH_32 && src->width != X86_WIDTH_64)
      return enc_fail(enc, "CVTSI2SS/SD source width must be 32 or 64");
    if (!plan_rm(enc, src, xmm_code(dst->u.reg), false, &p)) return false;
    emit_mrm_op(e, legacy, src->width == X86_WIDTH_64, &p, op, 2);
    return true;
  }

  case X86_CVTSS2SI:
  case X86_CVTSD2SI:
  case X86_CVTTSS2SI:
  case X86_CVTTSD2SI: {
    bool single = inst->op == X86_CVTSS2SI || inst->op == X86_CVTTSS2SI;
    bool truncate = inst->op == X86_CVTTSS2SI ||
                    inst->op == X86_CVTTSD2SI;
    X86Width src_w = single ? X86_WIDTH_32 : X86_WIDTH_64;
    uint8_t legacy = single ? 0xF3 : 0xF2;
    uint8_t op[2] = {0x0F, truncate ? 0x2C : 0x2D};
    RmPlan p;
    if (!is_none(&inst->src2))
      return enc_fail(enc, "CVT*2SI takes two operands");
    if (dst->kind != X86_OPK_REG || !is_gpr(dst->u.reg))
      return enc_fail(enc, "CVT*2SI destination must be a GPR");
    if (dst->width != X86_WIDTH_32 && dst->width != X86_WIDTH_64)
      return enc_fail(enc, "CVT*2SI destination width must be 32 or 64");
    if (src->kind == X86_OPK_REG) {
      if (!is_xmm_reg_width(src, src_w))
        return enc_fail(enc, "CVT*2SI source must be an XMM register or "
                             "memory with the matching scalar width");
    } else if (!is_memlike(src) || src->width != src_w) {
      return enc_fail(enc, "CVT*2SI source must be an XMM register or "
                           "memory with the matching scalar width");
    }
    if (!plan_rm(enc, src, gpr_code(dst->u.reg), false, &p)) return false;
    emit_mrm_op(e, legacy, dst->width == X86_WIDTH_64, &p, op, 2);
    return true;
  }

  case X86_XORPS:
  case X86_XORPD: {
    uint8_t legacy = inst->op == X86_XORPD ? 0x66 : 0x00;
    uint8_t op[2] = {0x0F, 0x57};
    RmPlan p;
    if (!is_none(&inst->src2))
      return enc_fail(enc, "XORPS/XORPD takes two operands");
    if (!is_xmm_reg_scalar(dst))
      return enc_fail(enc, "XORPS/XORPD destination must be an XMM register");
    if (src->kind == X86_OPK_REG) {
      if (!is_xmm_reg_scalar(src))
        return enc_fail(enc, "XORPS/XORPD source must be an XMM register or "
                             "memory");
    } else if (!is_memlike(src) ||
               (src->width != X86_WIDTH_32 && src->width != X86_WIDTH_64)) {
      return enc_fail(enc, "XORPS/XORPD source must be an XMM register or "
                           "memory");
    }
    if (!plan_rm(enc, src, xmm_code(dst->u.reg), false, &p)) return false;
    emit_mrm_op(e, legacy, false, &p, op, 2);
    return true;
  }

  default:
    return enc_fail(enc, "unsupported SSE opcode");
  }
}

static bool encode_inst(X86Encoder *enc, const X86Inst *inst, Emit *e) {
  switch (inst->op) {
  case X86_MOV:
    return encode_mov(enc, inst, e);
  case X86_MOVZX:
    return encode_movx(enc, inst, e, false);
  case X86_MOVSX:
    return encode_movx(enc, inst, e, true);
  case X86_LEA:
    return encode_lea(enc, inst, e);
  case X86_ADD:
    return encode_alu(enc, inst, e, 0x00, 0);
  case X86_OR:
    return encode_alu(enc, inst, e, 0x08, 1);
  case X86_AND:
    return encode_alu(enc, inst, e, 0x20, 4);
  case X86_SUB:
    return encode_alu(enc, inst, e, 0x28, 5);
  case X86_XOR:
    return encode_alu(enc, inst, e, 0x30, 6);
  case X86_CMP:
    return encode_alu(enc, inst, e, 0x38, 7);
  case X86_TEST:
    return encode_test(enc, inst, e);
  case X86_IMUL:
    return encode_imul(enc, inst, e);
  case X86_IDIV:
    return encode_group3(enc, inst, e, 7, "IDIV");
  case X86_DIV:
    return encode_group3(enc, inst, e, 6, "DIV");
  case X86_NEG:
    return encode_group3(enc, inst, e, 3, "NEG");
  case X86_NOT:
    return encode_group3(enc, inst, e, 2, "NOT");
  case X86_SHL:
    return encode_shift(enc, inst, e, 4, "SHL");
  case X86_SHR:
    return encode_shift(enc, inst, e, 5, "SHR");
  case X86_SAR:
    return encode_shift(enc, inst, e, 7, "SAR");
  case X86_SETCC:
    return encode_setcc(enc, inst, e);
  case X86_JCC:
    return encode_jcc(enc, inst, e);
  case X86_JMP:
    return encode_jmp_call(enc, inst, e, false);
  case X86_CALL:
    return encode_jmp_call(enc, inst, e, true);
  case X86_RET:
    return encode_ret(enc, inst, e);
  case X86_PUSH:
    return encode_push(enc, inst, e);
  case X86_POP:
    return encode_pop(enc, inst, e);
  case X86_CQO:
    if (!is_none(&inst->dst) || !is_none(&inst->src) || !is_none(&inst->src2))
      return enc_fail(enc, "CQO takes no operands");
    emit_byte(e, 0x48);
    emit_byte(e, 0x99);
    return true;
  case X86_CDQ:
    if (!is_none(&inst->dst) || !is_none(&inst->src) || !is_none(&inst->src2))
      return enc_fail(enc, "CDQ takes no operands");
    emit_byte(e, 0x99);
    return true;
  case X86_LFENCE:
  case X86_MFENCE:
  case X86_SFENCE:
  case X86_PAUSE:
  case X86_RDTSC:
  case X86_RDTSCP: {
    static const uint8_t lfence[] = {0x0F, 0xAE, 0xE8};
    static const uint8_t mfence[] = {0x0F, 0xAE, 0xF0};
    static const uint8_t sfence[] = {0x0F, 0xAE, 0xF8};
    static const uint8_t pause[] = {0xF3, 0x90};
    static const uint8_t rdtsc[] = {0x0F, 0x31};
    static const uint8_t rdtscp[] = {0x0F, 0x01, 0xF9};
    const uint8_t *bytes;
    size_t len;
    size_t i;

    if (!is_none(&inst->dst) || !is_none(&inst->src) ||
        !is_none(&inst->src2))
      return enc_fail(enc, "fixed opcode takes no operands");
    switch (inst->op) {
    case X86_LFENCE:
      bytes = lfence;
      len = sizeof lfence;
      break;
    case X86_MFENCE:
      bytes = mfence;
      len = sizeof mfence;
      break;
    case X86_SFENCE:
      bytes = sfence;
      len = sizeof sfence;
      break;
    case X86_PAUSE:
      bytes = pause;
      len = sizeof pause;
      break;
    case X86_RDTSC:
      bytes = rdtsc;
      len = sizeof rdtsc;
      break;
    default:
      bytes = rdtscp;
      len = sizeof rdtscp;
      break;
    }
    for (i = 0; i < len; i++) emit_byte(e, bytes[i]);
    return true;
  }
  case X86_XCHG:
    return encode_xchg(enc, inst, e);
  case X86_MOVSS:
  case X86_MOVSD:
  case X86_ADDSS:
  case X86_SUBSS:
  case X86_MULSS:
  case X86_DIVSS:
  case X86_ADDSD:
  case X86_SUBSD:
  case X86_MULSD:
  case X86_DIVSD:
  case X86_UCOMISS:
  case X86_UCOMISD:
  case X86_CVTSI2SS:
  case X86_CVTSI2SD:
  case X86_CVTSS2SI:
  case X86_CVTSD2SI:
  case X86_CVTTSS2SI:
  case X86_CVTTSD2SI:
  case X86_CVTSS2SD:
  case X86_CVTSD2SS:
  case X86_XORPS:
  case X86_XORPD:
    return encode_sse(enc, inst, e);
  default:
    return enc_fail(enc, "unknown instruction opcode");
  }
}

X86Op x86_reg(X86Reg reg, X86Width width) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_REG;
  op.width = width;
  op.u.reg = reg;
  return op;
}

X86Op x86_imm(int64_t value) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_IMM;
  op.u.imm.value = (uint64_t)value;
  op.u.imm.is_signed = true;
  return op;
}

X86Op x86_uimm(uint64_t value) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_IMM;
  op.u.imm.value = value;
  op.u.imm.is_signed = false;
  return op;
}

X86Op x86_mem(X86Width width, X86Reg base, X86Reg index, uint8_t scale,
              int32_t disp) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_MEM;
  op.width = width;
  op.u.mem.base = base;
  op.u.mem.index = index;
  op.u.mem.scale = scale;
  op.u.mem.disp = disp;
  return op;
}

X86Op x86_mem_base(X86Width width, X86Reg base, int32_t disp) {
  return x86_mem(width, base, X86_REG_NONE, 0, disp);
}

X86Op x86_fs_base(X86Width width, int32_t disp) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_MEM;
  op.width = width;
  op.u.mem.base = X86_REG_NONE;
  op.u.mem.index = X86_REG_NONE;
  op.u.mem.scale = 0;
  op.u.mem.disp = disp;
  op.u.mem.seg = X86_SEG_FS;
  return op;
}

X86Op x86_rip_sym(X86Width width, const char *symbol, int32_t addend) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_RIP_SYM;
  op.width = width;
  op.u.sym.name = symbol;
  op.u.sym.addend = addend;
  return op;
}

X86Op x86_tpoff_sym(X86Width width, X86Reg base, const char *symbol,
                    int32_t addend) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_TPOFF_SYM;
  op.width = width;
  op.u.sym.name = symbol;
  op.u.sym.addend = addend;
  op.u.sym.base = base;
  return op;
}

X86Op x86_symbol(const char *symbol, int32_t addend) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_SYMBOL;
  op.u.sym.name = symbol;
  op.u.sym.addend = addend;
  return op;
}

X86Op x86_label(const char *name) {
  X86Op op;
  memset(&op, 0, sizeof op);
  op.kind = X86_OPK_LABEL;
  op.u.sym.name = name;
  return op;
}

X86Inst x86_inst0(X86Opcode op) {
  X86Inst inst;
  memset(&inst, 0, sizeof inst);
  inst.op = op;
  return inst;
}

X86Inst x86_inst1(X86Opcode op, X86Op dst) {
  X86Inst inst = x86_inst0(op);
  inst.dst = dst;
  return inst;
}

X86Inst x86_inst2(X86Opcode op, X86Op dst, X86Op src) {
  X86Inst inst = x86_inst0(op);
  inst.dst = dst;
  inst.src = src;
  return inst;
}

X86Inst x86_inst3(X86Opcode op, X86Op dst, X86Op src, X86Op src2) {
  X86Inst inst = x86_inst0(op);
  inst.dst = dst;
  inst.src = src;
  inst.src2 = src2;
  return inst;
}

X86Inst x86_inst_cc(X86Opcode op, X86CC cc, X86Op dst) {
  X86Inst inst = x86_inst0(op);
  inst.cc = cc;
  inst.dst = dst;
  return inst;
}

X86Encoder *x86_encoder_new(void) {
  X86Encoder *enc = calloc(1, sizeof *enc);
  return enc;
}

void x86_encoder_free(X86Encoder *enc) {
  size_t i;
  if (enc == NULL) return;
  for (i = 0; i < enc->reloc_len; i++)
    free((void *)enc->relocs[i].symbol);
  for (i = 0; i < enc->fixup_len; i++) free(enc->fixups[i].label);
  for (i = 0; i < enc->label_len; i++) free(enc->labels[i].name);
  free(enc->relocs);
  free(enc->fixups);
  free(enc->labels);
  free(enc->code);
  free(enc);
}

int x86_label_define(X86Encoder *enc, const char *name) {
  char *copy;
  size_t i;
  if (enc == NULL) return -1;
  if (enc->failed) return -1;
  if (enc->finished) {
    enc_fail(enc, "encoder is already finished");
    return -1;
  }
  if (name == NULL || name[0] == '\0') {
    enc_fail(enc, "label name is empty");
    return -1;
  }
  for (i = 0; i < enc->label_len; i++) {
    if (strcmp(enc->labels[i].name, name) == 0) {
      enc_fail(enc, "duplicate label '%s'", name);
      return -1;
    }
  }
  copy = dup_name(name);
  if (copy == NULL) {
    enc_fail(enc, "out of memory");
    return -1;
  }
  if (!reserve_labels(enc, 1)) {
    free(copy);
    return -1;
  }
  enc->labels[enc->label_len].name = copy;
  enc->labels[enc->label_len].offset = enc->code_len;
  enc->label_len++;
  return 0;
}

static bool begin_emit(X86Encoder *enc) {
  if (enc->failed) return false;
  if (enc->finished) {
    enc_fail(enc, "encoder is already finished");
    return false;
  }
  return true;
}

/* Append the bytes produced by one encode_* call, copying reloc/fixup data. */
static int append_emit(X86Encoder *enc, Emit *e) {
  char *reloc_name = NULL;
  char *fixup_name = NULL;
  size_t base;

  if (e->overflow || e->b.len > sizeof e->b.bytes) {
    enc_fail(enc, "encoded instruction exceeds internal buffer");
    return -1;
  }
  if (e->b.has_reloc && e->b.reloc_kind == X86_RELOC_PCREL32) {
    size_t trailing = e->b.len - e->b.reloc_field_end;
    e->b.reloc_addend -= (int64_t)(4 + trailing);
  }

  if (e->b.has_reloc) {
    reloc_name = dup_name(e->b.reloc_symbol);
    if (reloc_name == NULL) {
      enc_fail(enc, "out of memory");
      return -1;
    }
  }
  if (e->b.has_fixup) {
    fixup_name = dup_name(e->b.fixup_label);
    if (fixup_name == NULL) {
      free(reloc_name);
      enc_fail(enc, "out of memory");
      return -1;
    }
  }
  if (!reserve_code(enc, e->b.len) ||
      (e->b.has_reloc && !reserve_relocs(enc, 1)) ||
      (e->b.has_fixup && !reserve_fixups(enc, 1))) {
    free(reloc_name);
    free(fixup_name);
    return -1;
  }

  base = enc->code_len;
  memcpy(enc->code + base, e->b.bytes, e->b.len);
  enc->code_len += e->b.len;
  if (e->b.has_reloc) {
    X86Reloc *r = &enc->relocs[enc->reloc_len++];
    r->kind = e->b.reloc_kind;
    r->symbol = reloc_name;
    r->offset = base + e->b.reloc_offset;
    r->addend = e->b.reloc_addend;
  }
  if (e->b.has_fixup) {
    FixupEntry *f = &enc->fixups[enc->fixup_len++];
    f->label = fixup_name;
    f->offset = base + e->b.fixup_offset;
  }
  return 0;
}

int x86_emit(X86Encoder *enc, const X86Inst *inst) {
  Emit e;

  if (enc == NULL) return -1;
  if (inst == NULL) {
    enc_fail(enc, "null instruction");
    return -1;
  }
  if (!begin_emit(enc)) return -1;

  memset(&e, 0, sizeof e);
  if (!encode_inst(enc, inst, &e)) {
    enc->failed = true;
    return -1;
  }
  return append_emit(enc, &e);
}

/*
 * One-operand INC/DEC (group 4/5) for callers without an X86Opcode entry:
 * ext 0 encodes INC, nonzero encodes DEC.  Byte layout matches the other
 * one-operand group forms: [66][REX] FE/FF /modrm(reg=ext).
 */
int x86_emit_inc_dec(X86Encoder *enc, X86Op dst, int dec) {
  Emit e;

  if (enc == NULL) return -1;
  if (!begin_emit(enc)) return -1;

  memset(&e, 0, sizeof e);
  if (!encode_group_ext(enc, &dst, dec ? 1u : 0u, 0xFE, 0xFF, dec ? "dec" : "inc",
                        &e)) {
    enc->failed = true;
    return -1;
  }
  return append_emit(enc, &e);
}

int x86_emit_nop(X86Encoder *enc) {
  Emit e;

  if (enc == NULL) return -1;
  if (!begin_emit(enc)) return -1;

  memset(&e, 0, sizeof e);
  emit_byte(&e, 0x90);
  return append_emit(enc, &e);
}

int x86_emit_leave(X86Encoder *enc) {
  Emit e;

  if (enc == NULL) return -1;
  if (!begin_emit(enc)) return -1;

  memset(&e, 0, sizeof e);
  emit_byte(&e, 0xC9);
  return append_emit(enc, &e);
}

int x86_encoder_finish(X86Encoder *enc) {
  size_t i;
  if (enc == NULL) return -1;
  if (enc->failed) return -1;
  if (enc->finished) return 0;

  for (i = 0; i < enc->fixup_len; i++) {
    FixupEntry *f = &enc->fixups[i];
    const LabelEntry *label = NULL;
    size_t j;
    int64_t disp;
    for (j = 0; j < enc->label_len; j++) {
      if (strcmp(enc->labels[j].name, f->label) == 0) {
        label = &enc->labels[j];
        break;
      }
    }
    if (label == NULL) {
      enc_fail(enc, "undefined label '%s'", f->label);
      return -1;
    }
    if (f->offset > enc->code_len || enc->code_len - f->offset < 4) {
      enc_fail(enc, "corrupt branch fixup");
      return -1;
    }
    disp = (int64_t)label->offset - (int64_t)(f->offset + 4);
    if (disp < (-2147483647LL - 1) || disp > 2147483647LL) {
      enc_fail(enc, "branch to label '%s' exceeds rel32 range", f->label);
      return -1;
    }
  }

  for (i = 0; i < enc->fixup_len; i++) {
    FixupEntry *f = &enc->fixups[i];
    const LabelEntry *label = NULL;
    size_t j;
    int64_t disp;
    uint32_t u;
    for (j = 0; j < enc->label_len; j++) {
      if (strcmp(enc->labels[j].name, f->label) == 0) {
        label = &enc->labels[j];
        break;
      }
    }
    disp = (int64_t)label->offset - (int64_t)(f->offset + 4);
    u = (uint32_t)(int32_t)disp;
    enc->code[f->offset + 0] = (uint8_t)(u & 0xFFu);
    enc->code[f->offset + 1] = (uint8_t)((u >> 8) & 0xFFu);
    enc->code[f->offset + 2] = (uint8_t)((u >> 16) & 0xFFu);
    enc->code[f->offset + 3] = (uint8_t)((u >> 24) & 0xFFu);
  }

  enc->finished = true;
  return 0;
}

const uint8_t *x86_encoder_code(const X86Encoder *enc) {
  return enc != NULL ? enc->code : NULL;
}

size_t x86_encoder_code_size(const X86Encoder *enc) {
  return enc != NULL ? enc->code_len : 0;
}

size_t x86_encoder_reloc_count(const X86Encoder *enc) {
  return enc != NULL ? enc->reloc_len : 0;
}

const X86Reloc *x86_encoder_reloc(const X86Encoder *enc, size_t index) {
  if (enc == NULL || index >= enc->reloc_len) return NULL;
  return &enc->relocs[index];
}

const X86Reloc *x86_encoder_relocs(const X86Encoder *enc) {
  if (enc == NULL || enc->reloc_len == 0) return NULL;
  return enc->relocs;
}

const char *x86_encoder_error(const X86Encoder *enc) {
  return enc != NULL ? enc->error : NULL;
}
