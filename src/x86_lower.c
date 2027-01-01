#include "qcc/x86_lower.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/alloc.h"
#include "qcc/x86.h"
#include "qcc/x86_abi.h"
#include "qcc/x86_asm.h"

static char lower_error_text[512];

static void lower_set_error(const char *fmt, ...) {
  va_list ap;

  if (lower_error_text[0] != '\0')
    return;
  va_start(ap, fmt);
  vsnprintf(lower_error_text, sizeof lower_error_text, fmt, ap);
  va_end(ap);
}

typedef struct {
  char *name;
  X86SymbolId id;
} LowerSymbol;

typedef struct {
  X86Section section;
  uint64_t offset;
  X86RelocKind kind;
  char *symbol;
  int64_t addend;
} PendingReloc;

typedef struct {
  const IrModule *module;
  const Target *target;
  X86Abi abi;
  X86ObjectFormat format;
  X86Object *obj;
  LowerSymbol *syms;
  size_t nsyms;
  size_t sym_cap;
  PendingReloc *pending;
  size_t npending;
  size_t pending_cap;
} Lower;

typedef struct {
  Lower *low;
  const IrFunction *fn;
  X86Encoder *enc;
  X86FrameLayout frame;
  size_t ntemps;
  int32_t *slot_disp;
  size_t *alloc_rsp;
  unsigned char *has_alloc;
  int32_t scratch_disp;
  size_t max_phi;
  int32_t *phi_disp;
  const IrBlock **blocks;
  size_t nblocks;
  unsigned label_serial;
  int32_t va_save_disp;
  size_t named_params;
  unsigned named_gp_regs;
  unsigned named_xmm_regs;
  size_t named_stack_bytes;
} FuncCtx;

static int is_float_type(IrType t) { return t == IR_S || t == IR_D; }

static int is_int_type(IrType t) {
  return t == IR_W || t == IR_L || t == IR_PTR;
}

static int is_64bit_int_type(IrType t) { return t == IR_L || t == IR_PTR; }

static const char *type_name(IrType t) {
  switch (t) {
  case IR_VOID:
    return "void";
  case IR_W:
    return "w";
  case IR_L:
    return "l";
  case IR_PTR:
    return "ptr";
  case IR_S:
    return "s";
  case IR_D:
    return "d";
  default:
    return "invalid";
  }
}

static X86Width gpr_width(IrType t) {
  return t == IR_W ? X86_WIDTH_32 : X86_WIDTH_64;
}

static X86Width fp_width(IrType t) {
  return t == IR_S ? X86_WIDTH_32 : X86_WIDTH_64;
}

static int size_add(size_t a, size_t b, size_t *out) {
  if (b > SIZE_MAX - a)
    return -1;
  *out = a + b;
  return 0;
}

static int contains_ci(const char *text, const char *needle) {
  size_t nlen;

  if (!text || !needle)
    return 0;
  nlen = strlen(needle);
  if (nlen == 0)
    return 1;
  for (; *text; text++) {
    size_t i;
    for (i = 0; i < nlen; i++) {
      char a = text[i];
      char b = needle[i];
      if (a == '\0')
        return 0;
      if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
      if (a != b)
        break;
    }
    if (i == nlen)
      return 1;
  }
  return 0;
}

static int target_abi_config(const Target *target, X86Abi *abi,
                             X86ObjectFormat *format) {
  const TargetTypeInfo *ptr;
  const char *triple;
  const char *name;
  int is_x86;
  int is_windows;

  if (!target) {
    lower_set_error("target is NULL");
    return -1;
  }
  if (target->byte_bits != 8 || !target->little_endian) {
    lower_set_error("target '%s' is not a little-endian 8-bit-byte x86-64 "
                    "target",
                    target->name ? target->name : "<unnamed>");
    return -1;
  }
  ptr = target_type_info(target, TARGET_TYPE_POINTER);
  if (!ptr || ptr->size != 8 || ptr->align != 8) {
    lower_set_error("target '%s' does not have 8-byte pointers",
                    target->name ? target->name : "<unnamed>");
    return -1;
  }
  triple = target->triple ? target->triple : "";
  name = target->name ? target->name : "";
  is_x86 = contains_ci(triple, "x86_64") || contains_ci(triple, "x86-64") ||
           contains_ci(triple, "amd64") || contains_ci(name, "x86-64") ||
           contains_ci(name, "x86_64");
  if (!is_x86) {
    lower_set_error("unsupported target '%s' (%s): only x86-64 targets are "
                    "supported",
                    name, triple);
    return -1;
  }
  is_windows = contains_ci(triple, "mingw") || contains_ci(triple, "windows") ||
               contains_ci(triple, "win32") || contains_ci(triple, "msvc") ||
               contains_ci(name, "windows") || contains_ci(name, "win64");
  if (is_windows) {
    *abi = X86_ABI_WIN64;
    *format = X86_OBJECT_COFF64;
    return 0;
  }
  if (contains_ci(triple, "linux") || contains_ci(triple, "elf") ||
      contains_ci(triple, "sysv") || contains_ci(name, "linux")) {
    *abi = X86_ABI_SYSV;
    *format = X86_OBJECT_ELF64;
    return 0;
  }
  lower_set_error("unsupported target '%s' (%s): expected a Linux (ELF64) "
                  "or Windows (COFF64) x86-64 target",
                  name, triple);
  return -1;
}

static int obj_error(Lower *low, const char *what) {
  const char *msg = x86_object_error(low->obj);
  lower_set_error("%s: %s", what, (msg && *msg) ? msg : "object error");
  return -1;
}

static LowerSymbol *symtab_find(Lower *low, const char *name) {
  size_t i;

  for (i = 0; i < low->nsyms; i++) {
    if (strcmp(low->syms[i].name, name) == 0)
      return &low->syms[i];
  }
  return NULL;
}

static int symtab_record(Lower *low, const char *name, X86SymbolId id) {
  char *copy;
  LowerSymbol *grown;

  if (low->nsyms == low->sym_cap) {
    size_t newcap = low->sym_cap ? low->sym_cap * 2 : 16;
    if (newcap < low->sym_cap)
      return -1;
    grown = qcc_realloc_array(low->syms, newcap, sizeof *low->syms);
    if (!grown)
      return -1;
    low->syms = grown;
    low->sym_cap = newcap;
  }
  copy = strdup(name);
  if (!copy)
    return -1;
  low->syms[low->nsyms].name = copy;
  low->syms[low->nsyms].id = id;
  low->nsyms++;
  return 0;
}

static int define_symbol(Lower *low, const char *name, X86Section section,
                         uint64_t offset, uint64_t size, X86SymbolKind kind,
                         X86SymbolBinding binding) {
  X86SymbolId id = X86_SYMBOL_NONE;

  if (!name || !*name) {
    lower_set_error("symbol name is empty");
    return -1;
  }
  if (symtab_find(low, name)) {
    lower_set_error("duplicate symbol definition '%s'", name);
    return -1;
  }
  if (x86_object_add_symbol(low->obj, name, section, offset, size, kind,
                            binding, &id) != 0)
    return obj_error(low, "cannot define symbol");
  if (symtab_record(low, name, id) != 0) {
    lower_set_error("out of memory recording symbol '%s'", name);
    return -1;
  }
  return 0;
}

static int pending_add(Lower *low, X86Section section, uint64_t offset,
                       X86RelocKind kind, const char *symbol, int64_t addend) {
  PendingReloc *grown;
  char *copy;

  if (!symbol || !*symbol) {
    lower_set_error("relocation references an empty symbol name");
    return -1;
  }
  if (low->npending == low->pending_cap) {
    size_t newcap = low->pending_cap ? low->pending_cap * 2 : 16;
    if (newcap < low->pending_cap) {
      lower_set_error("out of memory growing relocation list");
      return -1;
    }
    grown = qcc_realloc_array(low->pending, newcap, sizeof *low->pending);
    if (!grown) {
      lower_set_error("out of memory growing relocation list");
      return -1;
    }
    low->pending = grown;
    low->pending_cap = newcap;
  }
  copy = strdup(symbol);
  if (!copy) {
    lower_set_error("out of memory copying relocation symbol");
    return -1;
  }
  low->pending[low->npending].section = section;
  low->pending[low->npending].offset = offset;
  low->pending[low->npending].kind = kind;
  low->pending[low->npending].symbol = copy;
  low->pending[low->npending].addend = addend;
  low->npending++;
  return 0;
}

static int current_section_size(Lower *low, X86Section section,
                                uint64_t *out_size) {
  if (x86_object_section_size(low->obj, section, out_size) != 0) {
    lower_set_error("cannot query object section size");
    return -1;
  }
  return 0;
}

static int section_align(Lower *low, X86Section section, uint64_t align) {
  uint64_t current;
  uint64_t aligned;

  if (align <= 1)
    return 0;
  if (align > 8192 || (align & (align - 1)) != 0) {
    lower_set_error("alignment %" PRIu64 " is not a power of two in [1, 8192]",
                    align);
    return -1;
  }
  if (current_section_size(low, section, &current) != 0)
    return -1;
  if (current > UINT64_MAX - (align - 1)) {
    lower_set_error("section size overflow while aligning");
    return -1;
  }
  aligned = (current + align - 1) & ~(align - 1);
  if (aligned == current)
    return 0;
  if (x86_object_section_align(low->obj, section, align) != 0)
    return obj_error(low, "cannot align object section");
  return 0;
}

static int section_append(Lower *low, X86Section section,
                          const unsigned char *bytes, size_t len) {
  uint64_t current;

  if (len == 0)
    return 0;
  if (current_section_size(low, section, &current) != 0)
    return -1;
  if ((uint64_t)len > UINT64_MAX - current) {
    lower_set_error("section size overflow while appending data");
    return -1;
  }
  if (x86_object_section_append(low->obj, section, bytes, (uint64_t)len) != 0)
    return obj_error(low, "cannot append object section bytes");
  return 0;
}

static int section_reserve(Lower *low, X86Section section, uint64_t len) {
  uint64_t current;

  if (len == 0)
    return 0;
  if (current_section_size(low, section, &current) != 0)
    return -1;
  if (len > UINT64_MAX - current) {
    lower_set_error("section size overflow while reserving bss");
    return -1;
  }
  if (x86_object_section_reserve(low->obj, section, len) != 0)
    return obj_error(low, "cannot reserve object section bytes");
  return 0;
}

static int emit_data(Lower *low, const IrData *data) {
  uint64_t align;
  uint64_t offset;
  size_t len;
  int has_patches;
  int all_zero = 1;
  int scalar = data->scalar;
  X86Section section;
  X86SymbolBinding binding;
  unsigned char *bytes = NULL;
  const IrDataPatch *patch;

  if (!data->name || !*data->name) {
    lower_set_error("data object has an empty name");
    return -1;
  }
  if (data->thread_local && low->format != X86_OBJECT_ELF64) {
    lower_set_error(
        "data '%s': thread-local storage is not supported for COFF64 targets",
        data->name);
    return -1;
  }
  has_patches = data->patches != NULL;
  if (scalar) {
    if (has_patches) {
      lower_set_error("data '%s': scalar data cannot contain pointer patches",
                      data->name);
      return -1;
    }
    if (data->width != 4 && data->width != 8) {
      lower_set_error("data '%s': unsupported scalar width %d", data->name,
                      data->width);
      return -1;
    }
    len = (size_t)data->width;
    all_zero = (data->init == 0);
    if (data->thread_local)
      section = all_zero ? X86_SECTION_TBSS : X86_SECTION_TDATA;
    else
      section = all_zero ? X86_SECTION_BSS : X86_SECTION_DATA;
    align = data->align > 0 ? (uint64_t)data->align : (uint64_t)data->width;
  } else {
    size_t i;
    len = data->length;
    if (!data->bytes && len != 0) {
      lower_set_error("data '%s': blob has no bytes", data->name);
      return -1;
    }
    for (i = 0; i < len; i++) {
      if ((unsigned char)data->bytes[i] != 0) {
        all_zero = 0;
        break;
      }
    }
    if (has_patches)
      section = data->thread_local ? X86_SECTION_TDATA : X86_SECTION_DATA;
    else if (all_zero)
      section = data->thread_local ? X86_SECTION_TBSS : X86_SECTION_BSS;
    else
      section = data->thread_local
                    ? X86_SECTION_TDATA
                    : (data->is_blob ? X86_SECTION_DATA
                                     : X86_SECTION_RODATA);
    align = data->align > 0 ? (uint64_t)data->align : 1;
  }
  for (patch = data->patches; patch; patch = patch->next) {
    if (!patch->symbol || !*patch->symbol) {
      lower_set_error("data '%s': pointer patch has an empty symbol name",
                      data->name);
      return -1;
    }
    if (patch->offset > len || len - patch->offset < 8) {
      lower_set_error("data '%s': pointer patch at offset %" PRIu64
                      " exceeds object size %zu",
                      data->name, (uint64_t)patch->offset, len);
      return -1;
    }
  }
  if (section_align(low, section, align) != 0)
    return -1;
  if (current_section_size(low, section, &offset) != 0)
    return -1;

  if (section == X86_SECTION_BSS || section == X86_SECTION_TBSS) {
    if (section_reserve(low, section, (uint64_t)len) != 0)
      return -1;
  } else {
    if (len != 0) {
      bytes = malloc(len);
      if (!bytes) {
        lower_set_error("out of memory building data '%s'", data->name);
        return -1;
      }
      if (scalar) {
        uint64_t value = (uint64_t)data->init;
        size_t i;
        for (i = 0; i < len; i++)
          bytes[i] = (unsigned char)((value >> (8u * i)) & 0xffu);
      } else {
        memcpy(bytes, data->bytes, len);
      }
      for (patch = data->patches; patch; patch = patch->next)
        memset(bytes + patch->offset, 0, 8);
    }
    if (section_append(low, section, bytes, len) != 0) {
      free(bytes);
      return -1;
    }
    free(bytes);
  }
  binding = data->exported ? X86_SYMBOL_GLOBAL : X86_SYMBOL_LOCAL;
  if (define_symbol(low, data->name, section, offset, (uint64_t)len,
                    data->thread_local ? X86_SYMBOL_TLS : X86_SYMBOL_DATA,
                    binding) != 0)
    return -1;
  for (patch = data->patches; patch; patch = patch->next) {
    if (pending_add(low, section, offset + (uint64_t)patch->offset,
                    X86_RELOC_ABS64, patch->symbol, patch->addend) != 0)
      return -1;
  }
  return 0;
}

static int emit_data_objects(Lower *low) {
  const IrData *data;

  for (data = low->module->data_first; data;
       data = ir_data_successor(data)) {
    if (emit_data(low, data) != 0)
      return -1;
  }
  return 0;
}

static int resolve_pending_relocs(Lower *low) {
  size_t i;

  for (i = 0; i < low->npending; i++) {
    PendingReloc *reloc = &low->pending[i];
    LowerSymbol *sym = symtab_find(low, reloc->symbol);
    X86SymbolId target;

    if (sym) {
      target = sym->id;
    } else if (x86_object_find_symbol(low->obj, reloc->symbol, &target) == 0) {
      /* Defined in this object, such as an inline-asm helper. */
    } else {
      int added = reloc->kind == X86_RELOC_TPOFF32
                      ? x86_object_add_undefined_tls(low->obj, reloc->symbol,
                                                     &target)
                      : x86_object_add_undefined(low->obj, reloc->symbol,
                                                 &target);
      if (added != 0)
        return obj_error(low, "cannot define undefined symbol");
      if (symtab_record(low, reloc->symbol, target) != 0) {
        lower_set_error("out of memory recording undefined symbol '%s'",
                        reloc->symbol);
        return -1;
      }
    }
    if (x86_object_add_reloc(low->obj, reloc->section, reloc->offset,
                             reloc->kind, target, reloc->addend) != 0)
      return obj_error(low, "cannot add relocation");
  }
  return 0;
}

/* ------------------------------------------------------------------------- */
/* Function lowering                                                          */

static int failf(FuncCtx *c, const char *fmt, ...) {
  char message[384];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(message, sizeof message, fmt, ap);
  va_end(ap);
  lower_set_error("function '%s': %s",
                  c && c->fn && c->fn->name ? c->fn->name : "<unknown>",
                  message);
  return -1;
}

static int emit_inst(FuncCtx *c, X86Inst inst) {
  if (x86_emit(c->enc, &inst) != 0)
    return failf(c, "encoder: %s", x86_encoder_error(c->enc));
  return 0;
}

#define EMIT(c, inst)                                                          \
  do {                                                                         \
    if (emit_inst((c), (inst)) != 0)                                           \
      return -1;                                                               \
  } while (0)

static int define_label(FuncCtx *c, const char *name) {
  if (x86_label_define(c->enc, name) != 0)
    return failf(c, "encoder: %s", x86_encoder_error(c->enc));
  return 0;
}

static int fresh_label(FuncCtx *c, char *buf, size_t cap) {
  int n = snprintf(buf, cap, ".Lc%u", c->label_serial++);
  if (n < 0 || (size_t)n >= cap)
    return failf(c, "internal label buffer overflow");
  return 0;
}

static int block_index(FuncCtx *c, const IrBlock *block) {
  size_t i;

  for (i = 0; i < c->nblocks; i++) {
    if (c->blocks[i] == block)
      return (int)i;
  }
  return -1;
}

static int block_label(FuncCtx *c, const IrBlock *block, char *buf,
                       size_t cap) {
  int idx = block_index(c, block);
  int n;

  if (idx < 0)
    return failf(c, "branch target block is not part of the function");
  n = snprintf(buf, cap, ".Lb%d", idx);
  if (n < 0 || (size_t)n >= cap)
    return failf(c, "internal block label buffer overflow");
  return 0;
}

static X86Op scratch_mem(FuncCtx *c, X86Width width) {
  return x86_mem_base(width, X86_REG_RBP, c->scratch_disp);
}

static int temp_op(FuncCtx *c, const IrTemp *temp, X86Width width,
                   X86Op *out) {
  size_t id;

  if (!temp)
    return failf(c, "expected a temporary operand");
  id = ir_temp_id(temp);
  if (id >= c->ntemps)
    return failf(c, "temporary id %zu is outside the frame", id);
  *out = x86_mem_base(width, X86_REG_RBP, c->slot_disp[id]);
  return 0;
}

static int local_offset_to_disp(FuncCtx *c, size_t local_offset,
                                int32_t *out) {
  int64_t disp;
  size_t rsp_offset;

  if (local_offset > SIZE_MAX - c->frame.local_offset ||
      (uint64_t)c->frame.frame_size > (uint64_t)INT64_MAX)
    return failf(c, "frame offset is out of range");
  rsp_offset = c->frame.local_offset + local_offset;
  if ((uint64_t)rsp_offset > (uint64_t)INT64_MAX)
    return failf(c, "frame offset is out of range");
  disp = (int64_t)rsp_offset - (int64_t)c->frame.frame_size;
  if (disp < INT32_MIN || disp > INT32_MAX)
    return failf(c, "frame offset %" PRId64
                  " does not fit a 32-bit displacement",
                  disp);
  *out = (int32_t)disp;
  return 0;
}

static int emit_tls_address(FuncCtx *c, X86Reg reg, const char *name) {
  X86Op dst = x86_reg(reg, X86_WIDTH_64);

  if (!name || !*name)
    return failf(c, "thread-local global has an empty symbol name");
  if (c->low->format != X86_OBJECT_ELF64)
    return failf(c, "thread-local global '%s' is not supported for COFF64 "
                    "targets",
                 name);
  EMIT(c, x86_inst2(X86_MOV, dst, x86_fs_base(X86_WIDTH_64, 0)));
  EMIT(c, x86_inst2(X86_LEA, dst,
                    x86_tpoff_sym(X86_WIDTH_64, reg, name, 0)));
  return 0;
}

static int load_gpr(FuncCtx *c, X86Reg reg, X86Width width, IrValue value) {
  X86Op dst = x86_reg(reg, width);

  if (width != X86_WIDTH_32 && width != X86_WIDTH_64)
    return failf(c, "internal error: invalid integer load width");
  if (width == X86_WIDTH_32 && value.type != IR_W)
    return failf(c, "expected a w value, got %s", type_name(value.type));
  if (width == X86_WIDTH_64 && !is_64bit_int_type(value.type))
    return failf(c, "expected an l/ptr value, got %s", type_name(value.type));
  if (value.tls) {
    if (width != X86_WIDTH_64)
      return failf(c, "thread-local global address cannot be loaded as a w "
                      "value");
    return emit_tls_address(c, reg, value.global);
  }
  if (value.temp) {
    X86Op mem;
    if (temp_op(c, value.temp, width, &mem) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, dst, mem));
    return 0;
  }
  if (value.global) {
    if (width != X86_WIDTH_64)
      return failf(c, "global address cannot be loaded as a w value");
    if (!*value.global)
      return failf(c, "global address has an empty symbol name");
    EMIT(c, x86_inst2(X86_MOV, dst, x86_symbol(value.global, 0)));
    return 0;
  }
  if (value.type == IR_VOID)
    return failf(c, "void value used as an operand");
  if (width == X86_WIDTH_32)
    EMIT(c, x86_inst2(X86_MOV, dst, x86_uimm((uint32_t)(uint64_t)value.imm)));
  else
    EMIT(c, x86_inst2(X86_MOV, dst, x86_imm(value.imm)));
  return 0;
}

static int load_bits64(FuncCtx *c, X86Reg reg, IrValue value) {
  X86Op dst = x86_reg(reg, X86_WIDTH_64);
  X86Op mem;

  if (value.tls)
    return emit_tls_address(c, reg, value.global);
  if (value.temp) {
    if (temp_op(c, value.temp, X86_WIDTH_64, &mem) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, dst, mem));
    return 0;
  }
  if (value.global) {
    if (!*value.global)
      return failf(c, "global address has an empty symbol name");
    EMIT(c, x86_inst2(X86_MOV, dst, x86_symbol(value.global, 0)));
    return 0;
  }
  if (value.type == IR_VOID)
    return failf(c, "void value used as an operand");
  EMIT(c, x86_inst2(X86_MOV, dst, x86_imm(value.imm)));
  return 0;
}

static int load_raw32(FuncCtx *c, X86Reg reg, IrValue value) {
  X86Op dst = x86_reg(reg, X86_WIDTH_32);
  X86Op mem;

  if (value.tls)
    return failf(c, "thread-local global '%s' is not supported",
                 value.global ? value.global : "<unnamed>");
  if (value.temp) {
    if (temp_op(c, value.temp, X86_WIDTH_32, &mem) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, dst, mem));
    return 0;
  }
  if (value.global)
    return failf(c, "global address used as a 32-bit floating value");
  if (value.type == IR_VOID)
    return failf(c, "void value used as an operand");
  EMIT(c, x86_inst2(X86_MOV, dst, x86_uimm((uint32_t)(uint64_t)value.imm)));
  return 0;
}

static int load_xmm(FuncCtx *c, X86Reg xmm, IrValue value) {
  X86Width width;
  X86Opcode mov;
  X86Op dst;
  X86Op mem;

  if (!is_float_type(value.type))
    return failf(c, "expected a floating-point value, got %s",
                 type_name(value.type));
  if (value.tls)
    return failf(c, "thread-local global used as a floating-point value");
  if (value.global)
    return failf(c, "global address used as a floating-point value");
  width = fp_width(value.type);
  mov = value.type == IR_S ? X86_MOVSS : X86_MOVSD;
  dst = x86_reg(xmm, width);
  if (value.temp) {
    if (temp_op(c, value.temp, width, &mem) != 0)
      return -1;
    EMIT(c, x86_inst2(mov, dst, mem));
    return 0;
  }
  if (value.type == IR_VOID)
    return failf(c, "void value used as an operand");
  EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                    x86_imm(value.imm)));
  EMIT(c, x86_inst2(X86_MOV, scratch_mem(c, X86_WIDTH_64),
                    x86_reg(X86_REG_RAX, X86_WIDTH_64)));
  EMIT(c, x86_inst2(mov, dst, scratch_mem(c, width)));
  return 0;
}

static int store_gpr_dest(FuncCtx *c, IrValue dest, X86Width width,
                          X86Reg reg) {
  X86Op mem;

  if (!dest.temp)
    return failf(c, "instruction destination is not a temporary");
  if (width == X86_WIDTH_32 && dest.type != IR_W)
    return failf(c, "internal error: storing a w value into %s",
                 type_name(dest.type));
  if (width == X86_WIDTH_64 && !is_64bit_int_type(dest.type))
    return failf(c, "internal error: storing an l/ptr value into %s",
                 type_name(dest.type));
  if (temp_op(c, dest.temp, width, &mem) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_MOV, mem, x86_reg(reg, width)));
  return 0;
}

static int store_xmm_to_temp(FuncCtx *c, IrValue dest, X86Reg xmm) {
  X86Width width;
  X86Opcode mov;
  X86Op mem;

  if (!dest.temp)
    return failf(c, "instruction destination is not a temporary");
  if (!is_float_type(dest.type))
    return failf(c, "internal error: storing a floating value into %s",
                 type_name(dest.type));
  width = fp_width(dest.type);
  mov = dest.type == IR_S ? X86_MOVSS : X86_MOVSD;
  if (temp_op(c, dest.temp, width, &mem) != 0)
    return -1;
  EMIT(c, x86_inst2(mov, mem, x86_reg(xmm, width)));
  return 0;
}

/* Store raw low bits of a GPR into any scalar temporary slot. */
static int store_raw_dest(FuncCtx *c, IrValue dest, X86Width width,
                          X86Reg reg) {
  X86Op mem;

  if (!dest.temp)
    return failf(c, "instruction destination is not a temporary");
  if (width != X86_WIDTH_32 && width != X86_WIDTH_64)
    return failf(c, "internal error: invalid raw store width");
  if (temp_op(c, dest.temp, width, &mem) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_MOV, mem, x86_reg(reg, width)));
  return 0;
}

static int load_address(FuncCtx *c, X86Reg reg, IrValue address) {
  if (address.type != IR_PTR && address.type != IR_L)
    return failf(c, "address operand must be a pointer, got %s",
                 type_name(address.type));
  return load_gpr(c, reg, X86_WIDTH_64, address);
}

static int store_value_to_mem(FuncCtx *c, int32_t disp, IrValue value) {
  X86Op mem;

  switch (value.type) {
  case IR_W:
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, value) != 0)
      return -1;
    mem = x86_mem_base(X86_WIDTH_32, X86_REG_RBP, disp);
    EMIT(c, x86_inst2(X86_MOV, mem, x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    return 0;
  case IR_L:
  case IR_PTR:
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, value) != 0)
      return -1;
    mem = x86_mem_base(X86_WIDTH_64, X86_REG_RBP, disp);
    EMIT(c, x86_inst2(X86_MOV, mem, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    return 0;
  case IR_S:
  case IR_D: {
    X86Width width = fp_width(value.type);
    X86Opcode mov = value.type == IR_S ? X86_MOVSS : X86_MOVSD;
    if (load_xmm(c, X86_REG_XMM0, value) != 0)
      return -1;
    mem = x86_mem_base(width, X86_REG_RBP, disp);
    EMIT(c, x86_inst2(mov, mem, x86_reg(X86_REG_XMM0, width)));
    return 0;
  }
  default:
    return failf(c, "cannot pass a value of type %s by stack",
                 type_name(value.type));
  }
}

static int emit_prologue(FuncCtx *c) {
  EMIT(c, x86_inst1(X86_PUSH, x86_reg(X86_REG_RBP, X86_WIDTH_64)));
  EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RBP, X86_WIDTH_64),
                    x86_reg(X86_REG_RSP, X86_WIDTH_64)));
  if (c->frame.frame_size != 0) {
    if (c->frame.frame_size > (size_t)INT32_MAX)
      return failf(c, "frame size %zu exceeds a 32-bit stack adjustment",
                   c->frame.frame_size);
    EMIT(c, x86_inst2(X86_SUB, x86_reg(X86_REG_RSP, X86_WIDTH_64),
                      x86_imm((int64_t)c->frame.frame_size)));
  }
  return 0;
}

static int emit_variadic_prologue(FuncCtx *c) {
  size_t i;

  if (!c->fn->variadic)
    return 0;
  if (c->low->abi == X86_ABI_WIN64) {
    static const X86Reg gprs[4] = {X86_REG_RCX, X86_REG_RDX, X86_REG_R8,
                                   X86_REG_R9};
    /* The caller owns the 32-byte shadow space; spill all four positional
     * GPR slots there so va_start can expose any unnamed argument. */
    for (i = 0; i < 4; i++) {
      int32_t disp = (int32_t)(16 + (int64_t)i * 8);
      EMIT(c, x86_inst2(X86_MOV,
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, disp),
                        x86_reg(gprs[i], X86_WIDTH_64)));
    }
    return 0;
  }
  {
    static const X86Reg gprs[6] = {X86_REG_RDI, X86_REG_RSI, X86_REG_RDX,
                                   X86_REG_RCX, X86_REG_R8,  X86_REG_R9};
    for (i = 0; i < 6; i++) {
      int64_t disp = (int64_t)c->va_save_disp + (int64_t)i * 8;
      if (disp < INT32_MIN || disp > INT32_MAX)
        return failf(c, "variadic save area displacement out of range");
      EMIT(c, x86_inst2(X86_MOV,
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, (int32_t)disp),
                        x86_reg(gprs[i], X86_WIDTH_64)));
    }
    for (i = 0; i < 8; i++) {
      int64_t disp = (int64_t)c->va_save_disp + 48 + (int64_t)i * 16;
      if (disp < INT32_MIN || disp > INT32_MAX)
        return failf(c, "variadic save area displacement out of range");
      EMIT(c, x86_inst2(
               X86_MOVSD,
               x86_mem_base(X86_WIDTH_64, X86_REG_RBP, (int32_t)disp),
               x86_reg((X86Reg)((int)X86_REG_XMM0 + (int)i), X86_WIDTH_64)));
    }
  }
  return 0;
}

static int emit_epilogue(FuncCtx *c) {
  EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RSP, X86_WIDTH_64),
                    x86_reg(X86_REG_RBP, X86_WIDTH_64)));
  EMIT(c, x86_inst1(X86_POP, x86_reg(X86_REG_RBP, X86_WIDTH_64)));
  EMIT(c, x86_inst0(X86_RET));
  return 0;
}

static int emit_param_copies(FuncCtx *c) {
  const IrParam *params[X86_ABI_MAX_ARGS];
  IrType types[X86_ABI_MAX_ARGS];
  X86CallPlan plan;
  char diag[160];
  X86Status status;
  const IrParam *p;
  size_t nparams = 0;
  size_t i;

  for (p = c->fn->params; p; p = p->next) {
    if (nparams >= X86_ABI_MAX_ARGS)
      return failf(c, "too many parameters (limit %d)", X86_ABI_MAX_ARGS);
    params[nparams] = p;
    types[nparams] = p->type;
    nparams++;
  }
  if (nparams == 0)
    return 0;
  status = x86_abi_plan_call(c->low->abi, IR_VOID, types, nparams, nparams, 0,
                             &plan, diag, sizeof diag);
  if (status != X86_OK)
    return failf(c, "parameter ABI plan failed: %s",
                 diag[0] ? diag : "invalid ABI classification");
  for (i = 0; i < nparams; i++) {
    const IrParam *param = params[i];
    const X86ArgLoc *loc = &plan.args[i];

    if (!param->value.temp)
      return failf(c, "parameter %zu has no temporary", i);
    switch (loc->kind) {
    case X86_LOC_GPR: {
      X86Width width = gpr_width(param->type);
      X86Op mem;
      if (!is_int_type(param->type))
        return failf(c, "internal error: integer parameter of type %s",
                     type_name(param->type));
      if (temp_op(c, param->value.temp, width, &mem) != 0)
        return -1;
      EMIT(c, x86_inst2(X86_MOV, mem, x86_reg((X86Reg)loc->reg, width)));
      break;
    }
    case X86_LOC_XMM: {
      X86Width width = fp_width(param->type);
      X86Opcode mov = param->type == IR_S ? X86_MOVSS : X86_MOVSD;
      X86Op mem;
      X86Reg xr = (X86Reg)((int)X86_REG_XMM0 + (int)loc->reg);
      if (!is_float_type(param->type))
        return failf(c, "internal error: xmm parameter of type %s",
                     type_name(param->type));
      if (temp_op(c, param->value.temp, width, &mem) != 0)
        return -1;
      EMIT(c, x86_inst2(mov, mem, x86_reg(xr, width)));
      break;
    }
    case X86_LOC_STACK: {
      int64_t disp64;
      X86Op src;
      if (loc->stack_offset < 0)
        return failf(c, "internal error: negative stack argument offset");
      disp64 = 16 + loc->stack_offset;
      if (disp64 > INT32_MAX)
        return failf(c, "incoming stack argument offset is out of range");
      switch (param->type) {
      case IR_W:
        src = x86_mem_base(X86_WIDTH_32, X86_REG_RBP, (int32_t)disp64);
        EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32), src));
        if (store_gpr_dest(c, param->value, X86_WIDTH_32, X86_REG_RAX) != 0)
          return -1;
        break;
      case IR_L:
      case IR_PTR:
        src = x86_mem_base(X86_WIDTH_64, X86_REG_RBP, (int32_t)disp64);
        EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64), src));
        if (store_gpr_dest(c, param->value, X86_WIDTH_64, X86_REG_RAX) != 0)
          return -1;
        break;
      case IR_S:
      case IR_D: {
        X86Width width = fp_width(param->type);
        X86Opcode mov = param->type == IR_S ? X86_MOVSS : X86_MOVSD;
        src = x86_mem_base(width, X86_REG_RBP, (int32_t)disp64);
        EMIT(c, x86_inst2(mov, x86_reg(X86_REG_XMM0, width), src));
        if (store_xmm_to_temp(c, param->value, X86_REG_XMM0) != 0)
          return -1;
        break;
      }
      default:
        return failf(c, "unsupported parameter type %s",
                     type_name(param->type));
      }
      break;
    }
    default:
      return failf(c, "internal error: bad parameter location kind");
    }
  }
  return 0;
}

static int plan_call_inst(FuncCtx *c, const IrInst *inst, X86CallPlan *plan) {
  IrType arg_types[X86_ABI_MAX_ARGS];
  size_t named;
  size_t i;
  char diag[160];
  X86Status status;

  if (inst->nargs > X86_ABI_MAX_ARGS)
    return failf(c, "call has %zu arguments (limit %d)", inst->nargs,
                 X86_ABI_MAX_ARGS);
  if (inst->args == NULL && inst->nargs != 0)
    return failf(c, "call argument array is NULL");
  for (i = 0; i < inst->nargs; i++)
    arg_types[i] = inst->args[i].type;
  named = inst->variadic ? inst->named_nargs : inst->nargs;
  if (named > inst->nargs)
    return failf(c, "variadic call names %zu of %zu arguments", named,
                 inst->nargs);
  status = x86_abi_plan_call(c->low->abi, inst->dest.type, arg_types,
                             inst->nargs, named, inst->variadic, plan, diag,
                             sizeof diag);
  if (status != X86_OK)
    return failf(c, "call ABI plan failed: %s",
                 diag[0] ? diag : "invalid ABI classification");
  return 0;
}

static int lower_intrinsic_call(FuncCtx *c, const IrInst *inst) {
  const char *name = inst->callee;
  X86Opcode op;
  IrValue dest = inst->dest;

  if (inst->indirect || name == NULL) return 0;
  if (strcmp(name, "__qcc_mm_lfence") == 0)
    op = X86_LFENCE;
  else if (strcmp(name, "__qcc_mm_mfence") == 0)
    op = X86_MFENCE;
  else if (strcmp(name, "__qcc_mm_sfence") == 0)
    op = X86_SFENCE;
  else if (strcmp(name, "__qcc_mm_pause") == 0)
    op = X86_PAUSE;
  else if (strcmp(name, "__qcc_rdtsc") == 0)
    op = X86_RDTSC;
  else if (strcmp(name, "__qcc_rdtscp") == 0)
    op = X86_RDTSCP;
  else
    return 0;

  if (op == X86_LFENCE || op == X86_MFENCE || op == X86_SFENCE ||
      op == X86_PAUSE) {
    if (inst->nargs != 0)
      return failf(c, "%s takes no arguments", name);
    if (dest.type != IR_VOID)
      return failf(c, "%s returns void", name);
    EMIT(c, x86_inst0(op));
    return 1;
  }

  if (dest.type != IR_VOID && dest.type != IR_L && dest.type != IR_PTR)
    return failf(c, "%s returns a 64-bit value, not %s", name,
                 type_name(dest.type));

  if (op == X86_RDTSC) {
    if (inst->nargs != 0)
      return failf(c, "%s takes no arguments", name);
    EMIT(c, x86_inst0(X86_RDTSC));
  } else {
    if (inst->nargs != 1)
      return failf(c, "%s takes one pointer argument", name);
    if (!is_64bit_int_type(inst->args[0].type))
      return failf(c, "%s expects a pointer argument, got %s", name,
                   type_name(inst->args[0].type));
    /* RDTSCP clobbers rcx, so the aux pointer lives in caller-saved r11. */
    if (load_gpr(c, X86_REG_R11, X86_WIDTH_64, inst->args[0]) != 0)
      return -1;
    EMIT(c, x86_inst0(X86_RDTSCP));
  }
  EMIT(c, x86_inst2(X86_SHL, x86_reg(X86_REG_RDX, X86_WIDTH_64),
                    x86_imm(32)));
  EMIT(c, x86_inst2(X86_OR, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                    x86_reg(X86_REG_RDX, X86_WIDTH_64)));
  if (op == X86_RDTSCP) {
    EMIT(c, x86_inst2(X86_MOV,
                      x86_mem_base(X86_WIDTH_32, X86_REG_R11, 0),
                      x86_reg(X86_REG_RCX, X86_WIDTH_32)));
  }
  if (dest.type != IR_VOID &&
      store_gpr_dest(c, dest, X86_WIDTH_64, X86_REG_RAX) != 0)
    return -1;
  return 1;
}

static int lower_call(FuncCtx *c, const IrInst *inst) {
  X86CallPlan plan;
  size_t i;
  int intrinsic;

  intrinsic = lower_intrinsic_call(c, inst);
  if (intrinsic != 0)
    return intrinsic < 0 ? -1 : 0;

  if (plan_call_inst(c, inst, &plan) != 0)
    return -1;
  if (inst->indirect) {
    if (inst->callee_val.type != IR_PTR && inst->callee_val.type != IR_L)
      return failf(c, "indirect callee must be a pointer, got %s",
                   type_name(inst->callee_val.type));
    /* r11 is not an argument register in either ABI and survives arg setup. */
    if (load_gpr(c, X86_REG_R11, X86_WIDTH_64, inst->callee_val) != 0)
      return -1;
  } else if (!inst->callee || !*inst->callee) {
    return failf(c, "direct call has an empty callee name");
  }

  /* Stack arguments first: this may use rax/xmm0 as scratch before the
   * register arguments are populated. */
  for (i = 0; i < inst->nargs; i++) {
    const X86ArgLoc *loc = &plan.args[i];
    int64_t disp64;
    if (loc->kind != X86_LOC_STACK)
      continue;
    if (loc->stack_offset < 0 ||
        (uint64_t)loc->stack_offset > (uint64_t)INT64_MAX ||
        (uint64_t)c->frame.frame_size > (uint64_t)INT64_MAX)
      return failf(c, "call stack argument offset is out of range");
    disp64 = loc->stack_offset - (int64_t)c->frame.frame_size;
    if (disp64 < INT32_MIN || disp64 > INT32_MAX)
      return failf(c, "call stack argument displacement is out of range");
    if (store_value_to_mem(c, (int32_t)disp64, inst->args[i]) != 0)
      return -1;
  }

  for (i = 0; i < inst->nargs; i++) {
    const X86ArgLoc *loc = &plan.args[i];
    IrValue arg = inst->args[i];

    if (loc->kind == X86_LOC_GPR) {
      X86Width width = gpr_width(arg.type);
      if (!is_int_type(arg.type))
        return failf(c, "argument %zu is not an integer for a GPR slot", i);
      if (load_gpr(c, (X86Reg)loc->reg, width, arg) != 0)
        return -1;
    } else if (loc->kind == X86_LOC_XMM) {
      X86Reg xr = (X86Reg)((int)X86_REG_XMM0 + (int)loc->reg);
      if (!is_float_type(arg.type))
        return failf(c, "argument %zu is not floating-point for an XMM slot",
                     i);
      if (load_xmm(c, xr, arg) != 0)
        return -1;
    } else if (loc->kind != X86_LOC_STACK) {
      return failf(c, "internal error: bad argument location kind");
    }
    if (loc->dup_kind == X86_LOC_GPR) {
      X86Reg dup = (X86Reg)loc->dup_reg;
      if (arg.type == IR_S) {
        if (load_raw32(c, dup, arg) != 0)
          return -1;
      } else if (arg.type == IR_D) {
        if (load_bits64(c, dup, arg) != 0)
          return -1;
      } else {
        return failf(c, "argument %zu cannot be duplicated into a GPR", i);
      }
    } else if (loc->dup_kind != X86_LOC_NONE) {
      return failf(c, "unsupported duplicate argument location");
    }
  }

  if (plan.var.al_required) {
    if (plan.var.al > 8)
      return failf(c, "internal error: xmm argument count %zu exceeds 8",
                   plan.var.al);
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_uimm((uint64_t)plan.var.al)));
  }
  if (inst->indirect) {
    EMIT(c, x86_inst1(X86_CALL, x86_reg(X86_REG_R11, X86_WIDTH_64)));
  } else {
    EMIT(c, x86_inst1(X86_CALL, x86_symbol(inst->callee, 0)));
  }

  if (inst->dest.type == IR_VOID)
    return 0;
  if (!inst->dest.temp)
    return failf(c, "call result is not a temporary");
  switch (inst->dest.type) {
  case IR_W:
    return store_gpr_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
  case IR_L:
  case IR_PTR:
    return store_gpr_dest(c, inst->dest, X86_WIDTH_64, X86_REG_RAX);
  case IR_S:
  case IR_D:
    return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
  default:
    return failf(c, "unsupported call result type %s",
                 type_name(inst->dest.type));
  }
}

static int lower_copy(FuncCtx *c, const IrInst *inst) {
  IrValue dest = inst->dest;
  IrValue src = inst->a;

  if (!dest.temp)
    return failf(c, "copy destination is not a temporary");
  if (is_float_type(dest.type)) {
    if (src.type != dest.type)
      return failf(c, "copy type mismatch %s -> %s", type_name(src.type),
                   type_name(dest.type));
    if (load_xmm(c, X86_REG_XMM0, src) != 0)
      return -1;
    return store_xmm_to_temp(c, dest, X86_REG_XMM0);
  }
  if (dest.type == IR_W) {
    if (src.type != IR_W)
      return failf(c, "copy type mismatch %s -> w", type_name(src.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, src) != 0)
      return -1;
    return store_gpr_dest(c, dest, X86_WIDTH_32, X86_REG_RAX);
  }
  if (is_64bit_int_type(dest.type)) {
    if (!is_64bit_int_type(src.type))
      return failf(c, "copy type mismatch %s -> %s", type_name(src.type),
                   type_name(dest.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, src) != 0)
      return -1;
    return store_gpr_dest(c, dest, X86_WIDTH_64, X86_REG_RAX);
  }
  return failf(c, "unsupported copy destination type %s",
               type_name(dest.type));
}

static int lower_neg(FuncCtx *c, const IrInst *inst) {
  IrType t = inst->dest.type;

  if (inst->a.type != t)
    return failf(c, "neg operand type mismatch");
  if (is_float_type(t)) {
    if (!inst->dest.temp)
      return failf(c, "neg destination is not a temporary");
    if (t == IR_S) {
      if (load_raw32(c, X86_REG_RAX, inst->a) != 0)
        return -1;
      EMIT(c, x86_inst2(X86_XOR, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0x80000000u)));
      return store_raw_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
    } else {
      if (load_bits64(c, X86_REG_RAX, inst->a) != 0)
        return -1;
      EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                        x86_imm((int64_t)(uint64_t)0x8000000000000000ULL)));
      EMIT(c, x86_inst2(X86_XOR, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)));
      return store_raw_dest(c, inst->dest, X86_WIDTH_64, X86_REG_RAX);
    }
  }
  if (!is_int_type(t))
    return failf(c, "unsupported neg type %s", type_name(t));
  {
    X86Width width = gpr_width(t);
    if (load_gpr(c, X86_REG_RAX, width, inst->a) != 0)
      return -1;
    EMIT(c, x86_inst1(X86_NEG, x86_reg(X86_REG_RAX, width)));
    return store_gpr_dest(c, inst->dest, width, X86_REG_RAX);
  }
}

static int lower_int_arith(FuncCtx *c, const IrInst *inst) {
  IrType t = inst->dest.type;
  X86Width width;
  X86Opcode opcode;

  if (!is_int_type(t))
    return failf(c, "integer arithmetic on %s", type_name(t));
  if (inst->a.type != t || inst->b.type != t)
    return failf(c, "arithmetic operand types must match destination type %s",
                 type_name(t));
  width = gpr_width(t);
  if (load_gpr(c, X86_REG_RAX, width, inst->a) != 0)
    return -1;
  if (load_gpr(c, X86_REG_RCX, width, inst->b) != 0)
    return -1;
  switch (inst->op) {
  case IR_ADD:
    opcode = X86_ADD;
    break;
  case IR_SUB:
    opcode = X86_SUB;
    break;
  case IR_MUL:
    opcode = X86_IMUL;
    break;
  case IR_AND:
    opcode = X86_AND;
    break;
  case IR_OR:
    opcode = X86_OR;
    break;
  case IR_XOR:
    opcode = X86_XOR;
    break;
  case IR_SHL:
    opcode = X86_SHL;
    break;
  case IR_SHR:
    opcode = X86_SHR;
    break;
  case IR_SAR:
    opcode = X86_SAR;
    break;
  default:
    return failf(c, "internal error: not an integer ALU operation");
  }
  if (inst->op == IR_SHL || inst->op == IR_SHR || inst->op == IR_SAR) {
    EMIT(c, x86_inst2(opcode, x86_reg(X86_REG_RAX, width),
                      x86_reg(X86_REG_RCX, X86_WIDTH_8)));
  } else {
    EMIT(c, x86_inst2(opcode, x86_reg(X86_REG_RAX, width),
                      x86_reg(X86_REG_RCX, width)));
  }
  return store_gpr_dest(c, inst->dest, width, X86_REG_RAX);
}

static int lower_int_div(FuncCtx *c, const IrInst *inst, int is_signed) {
  IrType t = inst->dest.type;
  X86Width width;
  int keep_rem = (inst->op == IR_REM || inst->op == IR_UREM);

  if (!is_int_type(t))
    return failf(c, "division on %s", type_name(t));
  if (inst->a.type != t || inst->b.type != t)
    return failf(c, "division operand types must match destination type %s",
                 type_name(t));
  width = gpr_width(t);
  if (load_gpr(c, X86_REG_RAX, width, inst->a) != 0)
    return -1;
  if (load_gpr(c, X86_REG_RCX, width, inst->b) != 0)
    return -1;
  if (is_signed) {
    EMIT(c, x86_inst0(width == X86_WIDTH_32 ? X86_CDQ : X86_CQO));
    EMIT(c, x86_inst1(X86_IDIV, x86_reg(X86_REG_RCX, width)));
  } else {
    X86Op zero = x86_reg(X86_REG_RDX, width);
    EMIT(c, x86_inst2(X86_XOR, zero, zero));
    EMIT(c, x86_inst1(X86_DIV, x86_reg(X86_REG_RCX, width)));
  }
  return store_gpr_dest(c, inst->dest, width,
                        keep_rem ? X86_REG_RDX : X86_REG_RAX);
}

static int lower_fp_arith(FuncCtx *c, const IrInst *inst) {
  IrType t = inst->dest.type;
  X86Width width;
  X86Opcode opcode;

  if (!is_float_type(t))
    return failf(c, "floating arithmetic on %s", type_name(t));
  if (inst->a.type != t || inst->b.type != t)
    return failf(c, "floating arithmetic operand types must match %s",
                 type_name(t));
  width = fp_width(t);
  if (load_xmm(c, X86_REG_XMM0, inst->a) != 0)
    return -1;
  if (load_xmm(c, X86_REG_XMM1, inst->b) != 0)
    return -1;
  if (t == IR_S) {
    switch (inst->op) {
    case IR_ADD:
      opcode = X86_ADDSS;
      break;
    case IR_SUB:
      opcode = X86_SUBSS;
      break;
    case IR_MUL:
      opcode = X86_MULSS;
      break;
    case IR_DIV:
      opcode = X86_DIVSS;
      break;
    default:
      return failf(c, "unsupported single-precision operation");
    }
  } else {
    switch (inst->op) {
    case IR_ADD:
      opcode = X86_ADDSD;
      break;
    case IR_SUB:
      opcode = X86_SUBSD;
      break;
    case IR_MUL:
      opcode = X86_MULSD;
      break;
    case IR_DIV:
      opcode = X86_DIVSD;
      break;
    default:
      return failf(c, "unsupported double-precision operation");
    }
  }
  EMIT(c, x86_inst2(opcode, x86_reg(X86_REG_XMM0, width),
                    x86_reg(X86_REG_XMM1, width)));
  return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
}

static X86CC int_condition(IrOp op) {
  switch (op) {
  case IR_EQ:
    return X86_CC_E;
  case IR_NE:
    return X86_CC_NE;
  case IR_LT:
    return X86_CC_L;
  case IR_LE:
    return X86_CC_LE;
  case IR_GT:
    return X86_CC_G;
  case IR_GE:
    return X86_CC_GE;
  case IR_ULT:
    return X86_CC_B;
  case IR_ULE:
    return X86_CC_BE;
  case IR_UGT:
    return X86_CC_A;
  case IR_UGE:
    return X86_CC_AE;
  default:
    return X86_CC_E;
  }
}

static int lower_int_compare(FuncCtx *c, const IrInst *inst) {
  IrType t = inst->a.type;
  X86Width width;
  X86CC cc;

  if (!is_int_type(t))
    return failf(c, "integer comparison on %s", type_name(t));
  if (inst->b.type != t || inst->dest.type != IR_W)
    return failf(c, "malformed integer comparison");
  width = gpr_width(t);
  cc = int_condition(inst->op);
  if (load_gpr(c, X86_REG_RAX, width, inst->a) != 0)
    return -1;
  if (load_gpr(c, X86_REG_RCX, width, inst->b) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_CMP, x86_reg(X86_REG_RAX, width),
                    x86_reg(X86_REG_RCX, width)));
  EMIT(c, x86_inst_cc(X86_SETCC, cc, x86_reg(X86_REG_RAX, X86_WIDTH_8)));
  EMIT(c, x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                    x86_reg(X86_REG_RAX, X86_WIDTH_8)));
  return store_gpr_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
}

static int lower_fp_compare(FuncCtx *c, const IrInst *inst) {
  IrType t = inst->a.type;
  X86Width width;
  X86Opcode cmp;
  int combine = 0;
  X86CC cc = X86_CC_E;
  X86CC pc = X86_CC_NP;

  if (!is_float_type(t))
    return failf(c, "floating comparison on %s", type_name(t));
  if (inst->b.type != t || inst->dest.type != IR_W)
    return failf(c, "malformed floating-point comparison");
  if (inst->op >= IR_ULT && inst->op <= IR_UGE)
    return failf(c, "unsigned floating-point comparison is not supported");
  width = fp_width(t);
  cmp = t == IR_S ? X86_UCOMISS : X86_UCOMISD;
  switch (inst->op) {
  case IR_EQ:
    cc = X86_CC_E;
    pc = X86_CC_NP;
    combine = 1; /* ordered equal */
    break;
  case IR_NE:
    cc = X86_CC_NE;
    pc = X86_CC_P;
    combine = 2; /* unordered or not equal */
    break;
  case IR_LT:
    cc = X86_CC_B;
    pc = X86_CC_NP;
    combine = 1;
    break;
  case IR_LE:
    cc = X86_CC_BE;
    pc = X86_CC_NP;
    combine = 1;
    break;
  case IR_GT:
    cc = X86_CC_A;
    combine = 0;
    break;
  case IR_GE:
    cc = X86_CC_AE;
    combine = 0;
    break;
  default:
    return failf(c, "unsupported floating-point comparison");
  }
  if (load_xmm(c, X86_REG_XMM0, inst->a) != 0)
    return -1;
  if (load_xmm(c, X86_REG_XMM1, inst->b) != 0)
    return -1;
  EMIT(c, x86_inst2(cmp, x86_reg(X86_REG_XMM0, width),
                    x86_reg(X86_REG_XMM1, width)));
  EMIT(c, x86_inst_cc(X86_SETCC, cc, x86_reg(X86_REG_RAX, X86_WIDTH_8)));
  if (combine != 0) {
    EMIT(c, x86_inst_cc(X86_SETCC, pc,
                        x86_reg(X86_REG_RCX, X86_WIDTH_8)));
    EMIT(c, x86_inst2(combine == 1 ? X86_AND : X86_OR,
                      x86_reg(X86_REG_RAX, X86_WIDTH_8),
                      x86_reg(X86_REG_RCX, X86_WIDTH_8)));
  }
  EMIT(c, x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                    x86_reg(X86_REG_RAX, X86_WIDTH_8)));
  return store_gpr_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
}

static int lower_extend(FuncCtx *c, const IrInst *inst, int is_signed) {
  if (!is_64bit_int_type(inst->dest.type) || inst->a.type != IR_W)
    return failf(c, "extension must widen w to l/ptr");
  if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, inst->a) != 0)
    return -1;
  if (is_signed) {
    EMIT(c, x86_inst2(X86_MOVSX, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
  }
  /* An unsigned 32-bit MOV already zero-extends to the full 64-bit GPR. */
  return store_gpr_dest(c, inst->dest, X86_WIDTH_64, X86_REG_RAX);
}

static int lower_trunc(FuncCtx *c, const IrInst *inst) {
  if (inst->dest.type != IR_W || !is_64bit_int_type(inst->a.type))
    return failf(c, "truncation must narrow l/ptr to w");
  if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, inst->a) != 0)
    return -1;
  return store_gpr_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
}

static int lower_fext(FuncCtx *c, const IrInst *inst) {
  if (inst->dest.type != IR_D || inst->a.type != IR_S)
    return failf(c, "fext must widen s to d");
  if (load_xmm(c, X86_REG_XMM0, inst->a) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_CVTSS2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                    x86_reg(X86_REG_XMM0, X86_WIDTH_32)));
  return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
}

static int lower_ftrunc(FuncCtx *c, const IrInst *inst) {
  if (inst->dest.type != IR_S || inst->a.type != IR_D)
    return failf(c, "ftrunc must narrow d to s");
  if (load_xmm(c, X86_REG_XMM0, inst->a) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_CVTSD2SS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                    x86_reg(X86_REG_XMM0, X86_WIDTH_64)));
  return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
}

static int lower_f2i(FuncCtx *c, const IrInst *inst, int is_unsigned) {
  int single;
  X86Width src_width;
  int dest64;

  if (!is_float_type(inst->a.type) ||
      (inst->dest.type != IR_W && inst->dest.type != IR_L))
    return failf(c, "f2i requires a floating source and w/l destination");
  single = inst->a.type == IR_S;
  src_width = single ? X86_WIDTH_32 : X86_WIDTH_64;
  dest64 = inst->dest.type == IR_L;
  if (load_xmm(c, X86_REG_XMM0, inst->a) != 0)
    return -1;

  if (!is_unsigned) {
    X86Width dst_width = dest64 ? X86_WIDTH_64 : X86_WIDTH_32;
    EMIT(c, x86_inst2(single ? X86_CVTTSS2SI : X86_CVTTSD2SI,
                      x86_reg(X86_REG_RAX, dst_width),
                      x86_reg(X86_REG_XMM0, src_width)));
    return store_gpr_dest(c, inst->dest, dst_width, X86_REG_RAX);
  }
  if (!dest64) {
    /* Convert to signed 64 bits then keep the low 32 bits; every unsigned
     * 32-bit value is exactly representable as a signed 64-bit integer. */
    EMIT(c, x86_inst2(single ? X86_CVTTSS2SI : X86_CVTTSD2SI,
                      x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_XMM0, src_width)));
    return store_gpr_dest(c, inst->dest, X86_WIDTH_32, X86_REG_RAX);
  }
  {
    char low_label[32];
    char done_label[32];
    uint64_t threshold =
        single ? (uint64_t)0x5f000000u : (uint64_t)0x43e0000000000000ULL;
    if (fresh_label(c, low_label, sizeof low_label) != 0 ||
        fresh_label(c, done_label, sizeof done_label) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_imm((int64_t)threshold)));
    EMIT(c, x86_inst2(X86_MOV, scratch_mem(c, X86_WIDTH_64),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    EMIT(c, x86_inst2(single ? X86_UCOMISS : X86_UCOMISD,
                      x86_reg(X86_REG_XMM0, src_width),
                      scratch_mem(c, src_width)));
    EMIT(c, x86_inst_cc(X86_JCC, X86_CC_B, x86_label(low_label)));
    EMIT(c, x86_inst2(single ? X86_SUBSS : X86_SUBSD,
                      x86_reg(X86_REG_XMM0, src_width),
                      scratch_mem(c, src_width)));
    EMIT(c, x86_inst2(single ? X86_CVTTSS2SI : X86_CVTTSD2SI,
                      x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_XMM0, src_width)));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                      x86_imm((int64_t)(uint64_t)0x8000000000000000ULL)));
    EMIT(c, x86_inst2(X86_XOR, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_RCX, X86_WIDTH_64)));
    EMIT(c, x86_inst1(X86_JMP, x86_label(done_label)));
    if (define_label(c, low_label) != 0)
      return -1;
    EMIT(c, x86_inst2(single ? X86_CVTTSS2SI : X86_CVTTSD2SI,
                      x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_XMM0, src_width)));
    if (define_label(c, done_label) != 0)
      return -1;
    return store_gpr_dest(c, inst->dest, X86_WIDTH_64, X86_REG_RAX);
  }
}

static int lower_i2f(FuncCtx *c, const IrInst *inst, int is_unsigned) {
  int single;
  X86Width fp_w;
  X86Opcode cvt;

  if (!is_float_type(inst->dest.type) ||
      (inst->a.type != IR_W && inst->a.type != IR_L))
    return failf(c, "i2f requires a w/l source and floating destination");
  single = inst->dest.type == IR_S;
  fp_w = single ? X86_WIDTH_32 : X86_WIDTH_64;
  cvt = single ? X86_CVTSI2SS : X86_CVTSI2SD;

  if (!is_unsigned) {
    X86Width src_w = gpr_width(inst->a.type);
    if (load_gpr(c, X86_REG_RAX, src_w, inst->a) != 0)
      return -1;
    EMIT(c, x86_inst2(cvt, x86_reg(X86_REG_XMM0, fp_w),
                      x86_reg(X86_REG_RAX, src_w)));
    return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
  }
  if (inst->a.type == IR_W) {
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, inst->a) != 0)
      return -1;
    EMIT(c, x86_inst2(cvt, x86_reg(X86_REG_XMM0, fp_w),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
  }
  {
    char low_label[32];
    char done_label[32];
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, inst->a) != 0)
      return -1;
    if (fresh_label(c, low_label, sizeof low_label) != 0 ||
        fresh_label(c, done_label, sizeof done_label) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    EMIT(c, x86_inst_cc(X86_JCC, X86_CC_NS, x86_label(low_label)));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    EMIT(c, x86_inst2(X86_SHR, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                      x86_imm(1)));
    EMIT(c, x86_inst2(X86_AND, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_uimm(1)));
    EMIT(c, x86_inst2(X86_OR, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    EMIT(c, x86_inst2(cvt, x86_reg(X86_REG_XMM0, fp_w),
                      x86_reg(X86_REG_RCX, X86_WIDTH_64)));
    EMIT(c, x86_inst2(single ? X86_ADDSS : X86_ADDSD,
                      x86_reg(X86_REG_XMM0, fp_w),
                      x86_reg(X86_REG_XMM0, fp_w)));
    EMIT(c, x86_inst1(X86_JMP, x86_label(done_label)));
    if (define_label(c, low_label) != 0)
      return -1;
    EMIT(c, x86_inst2(cvt, x86_reg(X86_REG_XMM0, fp_w),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    if (define_label(c, done_label) != 0)
      return -1;
    return store_xmm_to_temp(c, inst->dest, X86_REG_XMM0);
  }
}

static int lower_load(FuncCtx *c, const IrInst *inst) {
  IrValue dest = inst->dest;
  int width = inst->mem_width;

  if (!dest.temp)
    return failf(c, "load destination is not a temporary");
  if (width != 1 && width != 2 && width != 4 && width != 8)
    return failf(c, "load has unsupported width %d", width);
  if (load_address(c, X86_REG_R10, inst->a) != 0)
    return -1;
  if (width == 8) {
    if (dest.type == IR_D) {
      EMIT(c, x86_inst2(X86_MOVSD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0)));
      return store_xmm_to_temp(c, dest, X86_REG_XMM0);
    }
    if (!is_64bit_int_type(dest.type))
      return failf(c, "8-byte load requires l/ptr/d destination, got %s",
                   type_name(dest.type));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0)));
    return store_gpr_dest(c, dest, X86_WIDTH_64, X86_REG_RAX);
  }
  if (width == 4) {
    if (dest.type == IR_S) {
      EMIT(c, x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_32, X86_REG_R10, 0)));
      return store_xmm_to_temp(c, dest, X86_REG_XMM0);
    }
    if (dest.type != IR_W)
      return failf(c, "4-byte load requires w/s destination, got %s",
                   type_name(dest.type));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_mem_base(X86_WIDTH_32, X86_REG_R10, 0)));
    return store_gpr_dest(c, dest, X86_WIDTH_32, X86_REG_RAX);
  }
  if (dest.type != IR_W)
    return failf(c, "%d-byte load requires a w destination, got %s", width,
                 type_name(dest.type));
  {
    X86Width mem_w = width == 1 ? X86_WIDTH_8 : X86_WIDTH_16;
    X86Opcode opcode = inst->mem_signed ? X86_MOVSX : X86_MOVZX;
    EMIT(c, x86_inst2(opcode, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_mem_base(mem_w, X86_REG_R10, 0)));
    return store_gpr_dest(c, dest, X86_WIDTH_32, X86_REG_RAX);
  }
}

static int lower_store(FuncCtx *c, const IrInst *inst) {
  IrValue value = inst->a;
  int width = inst->mem_width;

  if (width != 1 && width != 2 && width != 4 && width != 8)
    return failf(c, "store has unsupported width %d", width);
  if (load_address(c, X86_REG_R10, inst->b) != 0)
    return -1;
  if (width == 8) {
    if (value.type == IR_D) {
      if (load_xmm(c, X86_REG_XMM0, value) != 0)
        return -1;
      EMIT(c, x86_inst2(X86_MOVSD,
                        x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_64)));
      return 0;
    }
    if (!is_64bit_int_type(value.type))
      return failf(c, "8-byte store requires l/ptr/d value, got %s",
                   type_name(value.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, value) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV,
                      x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    return 0;
  }
  if (width == 4) {
    if (value.type == IR_S) {
      if (load_xmm(c, X86_REG_XMM0, value) != 0)
        return -1;
      EMIT(c, x86_inst2(X86_MOVSS,
                        x86_mem_base(X86_WIDTH_32, X86_REG_R10, 0),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_32)));
      return 0;
    }
    if (value.type != IR_W)
      return failf(c, "4-byte store requires w/s value, got %s",
                   type_name(value.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, value) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV,
                      x86_mem_base(X86_WIDTH_32, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    return 0;
  }
  if (value.type != IR_W)
    return failf(c, "%d-byte store requires a w value, got %s", width,
                 type_name(value.type));
  if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, value) != 0)
    return -1;
  {
    X86Width mem_w = width == 1 ? X86_WIDTH_8 : X86_WIDTH_16;
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(mem_w, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, mem_w)));
  }
  return 0;
}

static int lower_alloc(FuncCtx *c, const IrInst *inst) {
  size_t id;
  int32_t disp;

  if (!inst->dest.temp || inst->dest.type != IR_PTR)
    return failf(c, "alloc destination must be a ptr temporary");
  id = ir_temp_id(inst->dest.temp);
  if (id >= c->ntemps || !c->has_alloc || !c->has_alloc[id])
    return failf(c, "alloc temporary has no reserved frame region");
  if (local_offset_to_disp(c, c->alloc_rsp[id], &disp) != 0)
    return -1;
  EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                    x86_mem_base(X86_WIDTH_64, X86_REG_RBP, disp)));
  return store_gpr_dest(c, inst->dest, X86_WIDTH_64, X86_REG_RAX);
}

static int phi_count(const IrBlock *block) {
  const IrInst *inst;
  int count = 0;

  for (inst = block->first; inst; inst = ir_inst_successor(inst)) {
    if (inst->op == IR_PHI)
      count++;
  }
  return count;
}

static int emit_phi_copies(FuncCtx *c, const IrBlock *pred,
                           const IrBlock *succ) {
  const IrInst *inst;
  size_t count = 0;

  if (phi_count(succ) == 0)
    return 0;
  /* Stage every incoming value into a frame slot before writing any phi
   * destination, so cyclic copies (for example a swap) are parallel. */
  for (inst = succ->first; inst; inst = ir_inst_successor(inst)) {
    const IrPhiArg *arg = NULL;
    size_t j;
    if (inst->op != IR_PHI)
      continue;
    for (j = 0; j < inst->nphi; j++) {
      if (inst->phi[j].block == pred) {
        arg = &inst->phi[j];
        break;
      }
    }
    if (!arg)
      return failf(c, "phi in block has no incoming value from predecessor");
    if (count >= c->max_phi)
      return failf(c, "internal error: phi staging area overflow");
    if (load_bits64(c, X86_REG_RAX, arg->value) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV,
                      x86_mem_base(X86_WIDTH_64, X86_REG_RBP,
                                   c->phi_disp[count]),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    count++;
  }
  count = 0;
  for (inst = succ->first; inst; inst = ir_inst_successor(inst)) {
    X86Op dst;
    if (inst->op != IR_PHI)
      continue;
    if (!inst->dest.temp)
      return failf(c, "phi destination is not a temporary");
    if (temp_op(c, inst->dest.temp, X86_WIDTH_64, &dst) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_RBP,
                                   c->phi_disp[count])));
    EMIT(c, x86_inst2(X86_MOV, dst, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    count++;
  }
  return 0;
}

static int emit_return(FuncCtx *c, IrValue value) {
  IrType result = c->fn->result;

  if (result == IR_VOID) {
    if (value.type != IR_VOID)
      return failf(c, "void function returns a value of type %s",
                   type_name(value.type));
  } else if (result == IR_W) {
    if (value.type != IR_W)
      return failf(c, "w function returns %s", type_name(value.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_32, value) != 0)
      return -1;
  } else if (is_64bit_int_type(result)) {
    if (!is_64bit_int_type(value.type))
      return failf(c, "l/ptr function returns %s", type_name(value.type));
    if (load_gpr(c, X86_REG_RAX, X86_WIDTH_64, value) != 0)
      return -1;
  } else if (is_float_type(result)) {
    if (value.type != result)
      return failf(c, "floating function returns %s instead of %s",
                   type_name(value.type), type_name(result));
    if (load_xmm(c, X86_REG_XMM0, value) != 0)
      return -1;
  } else {
    return failf(c, "unsupported function result type %s",
                 type_name(result));
  }
  return emit_epilogue(c);
}

static int emit_va_load_value(FuncCtx *c, IrType type, X86Reg addr_reg) {
  if (is_float_type(type)) {
    X86Width width = fp_width(type);
    X86Opcode mov = type == IR_S ? X86_MOVSS : X86_MOVSD;
    EMIT(c, x86_inst2(mov, x86_reg(X86_REG_XMM0, width),
                      x86_mem_base(width, addr_reg, 0)));
  } else if (type == IR_W) {
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_mem_base(X86_WIDTH_32, addr_reg, 0)));
  } else {
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, addr_reg, 0)));
  }
  return 0;
}

static int emit_va_store_value(FuncCtx *c, IrValue dest) {
  if (is_float_type(dest.type))
    return store_xmm_to_temp(c, dest, X86_REG_XMM0);
  return store_gpr_dest(c, dest, gpr_width(dest.type), X86_REG_RAX);
}

static int lower_vastart(FuncCtx *c, const IrInst *inst) {
  if (!c->fn->variadic)
    return failf(c, "va_start requires a variadic function");
  if (load_address(c, X86_REG_R10, inst->a) != 0)
    return -1;

  if (c->low->abi == X86_ABI_WIN64) {
    int64_t disp64 = 16 + (int64_t)c->named_params * 8;
    if (disp64 > INT32_MAX)
      return failf(c, "va_start argument area offset is out of range");
    EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_RBP,
                                   (int32_t)disp64)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    return 0;
  }
  {
    uint32_t gp_offset = c->named_gp_regs * 8u;
    uint32_t fp_offset = 48u + c->named_xmm_regs * 16u;
    int64_t overflow_disp = 16 + (int64_t)c->named_stack_bytes;

    if (c->named_gp_regs > 6 || c->named_xmm_regs > 8)
      return failf(c, "named parameter register count exceeds SysV limits");
    if (overflow_disp > INT32_MAX)
      return failf(c, "va_start overflow area offset is out of range");
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_uimm(gp_offset)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_32, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_uimm(fp_offset)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_32, X86_REG_R10, 4),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_RBP,
                                   (int32_t)overflow_disp)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R10, 8),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_RBP,
                                   c->va_save_disp)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R10, 16),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
  }
  return 0;
}

static int lower_vaend(FuncCtx *c, const IrInst *inst) {
  (void)inst;
  if (!c->fn->variadic)
    return failf(c, "va_end requires a variadic function");
  return 0;
}

static int lower_vaarg(FuncCtx *c, const IrInst *inst) {
  IrType type = inst->dest.type;
  int is_fp;

  if (!c->fn->variadic)
    return failf(c, "va_arg requires a variadic function");
  if (type != IR_W && type != IR_L && type != IR_PTR && type != IR_S &&
      type != IR_D)
    return failf(c, "unsupported va_arg result type %s", type_name(type));
  if (load_address(c, X86_REG_R10, inst->a) != 0)
    return -1;

  if (c->low->abi == X86_ABI_WIN64) {
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_R11, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0)));
    EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R11, 8)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R10, 0),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    if (emit_va_load_value(c, type, X86_REG_R11) != 0)
      return -1;
    return emit_va_store_value(c, inst->dest);
  }
  {
    char overflow_label[32];
    char done_label[32];
    int32_t field_off;
    uint32_t limit;
    uint32_t step;

    is_fp = is_float_type(type);
    field_off = is_fp ? 4 : 0;
    limit = is_fp ? X86_ABI_SYSV_VA_REG_SAVE_BYTES : 48u;
    step = is_fp ? 16u : 8u;
    if (fresh_label(c, overflow_label, sizeof overflow_label) != 0 ||
        fresh_label(c, done_label, sizeof done_label) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_mem_base(X86_WIDTH_32, X86_REG_R10, field_off)));
    EMIT(c, x86_inst2(X86_CMP, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_imm((int64_t)limit)));
    EMIT(c, x86_inst_cc(X86_JCC, X86_CC_AE, x86_label(overflow_label)));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_R11, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R10, 16)));
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_RDX, X86_WIDTH_32),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    EMIT(c, x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                      x86_imm((int64_t)step)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_32, X86_REG_R10,
                                            field_off),
                      x86_reg(X86_REG_RAX, X86_WIDTH_32)));
    EMIT(c, x86_inst2(X86_ADD, x86_reg(X86_REG_R11, X86_WIDTH_64),
                      x86_reg(X86_REG_RDX, X86_WIDTH_64)));
    if (emit_va_load_value(c, type, X86_REG_R11) != 0)
      return -1;
    EMIT(c, x86_inst1(X86_JMP, x86_label(done_label)));
    if (define_label(c, overflow_label) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_MOV, x86_reg(X86_REG_R11, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R10, 8)));
    EMIT(c, x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                      x86_mem_base(X86_WIDTH_64, X86_REG_R11, 8)));
    EMIT(c, x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R10, 8),
                      x86_reg(X86_REG_RAX, X86_WIDTH_64)));
    if (emit_va_load_value(c, type, X86_REG_R11) != 0)
      return -1;
    if (define_label(c, done_label) != 0)
      return -1;
    return emit_va_store_value(c, inst->dest);
  }
}

static int lower_instruction(FuncCtx *c, const IrInst *inst) {
  switch (inst->op) {
  case IR_COPY:
    return lower_copy(c, inst);
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
    if (is_float_type(inst->dest.type))
      return lower_fp_arith(c, inst);
    if (inst->op == IR_DIV)
      return lower_int_div(c, inst, 1);
    return lower_int_arith(c, inst);
  case IR_REM:
    return lower_int_div(c, inst, 1);
  case IR_UDIV:
  case IR_UREM:
    return lower_int_div(c, inst, 0);
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
  case IR_SAR:
    return lower_int_arith(c, inst);
  case IR_NEG:
    return lower_neg(c, inst);
  case IR_EQ:
  case IR_NE:
  case IR_LT:
  case IR_LE:
  case IR_GT:
  case IR_GE:
  case IR_ULT:
  case IR_ULE:
  case IR_UGT:
  case IR_UGE:
    if (is_float_type(inst->a.type))
      return lower_fp_compare(c, inst);
    return lower_int_compare(c, inst);
  case IR_EXT:
    return lower_extend(c, inst, 1);
  case IR_EXTU:
    return lower_extend(c, inst, 0);
  case IR_TRUNC:
    return lower_trunc(c, inst);
  case IR_F2I:
    return lower_f2i(c, inst, 0);
  case IR_F2UI:
    return lower_f2i(c, inst, 1);
  case IR_I2F:
    return lower_i2f(c, inst, 0);
  case IR_I2FUI:
    return lower_i2f(c, inst, 1);
  case IR_FEXT:
    return lower_fext(c, inst);
  case IR_FTRUNC:
    return lower_ftrunc(c, inst);
  case IR_LOAD:
    return lower_load(c, inst);
  case IR_STORE:
    return lower_store(c, inst);
  case IR_ALLOC:
    return lower_alloc(c, inst);
  case IR_PHI:
    return 0; /* emitted on incoming edges */
  case IR_CALL:
    return lower_call(c, inst);
  case IR_VASTART:
    return lower_vastart(c, inst);
  case IR_VAEND:
    return lower_vaend(c, inst);
  case IR_VAARG:
    return lower_vaarg(c, inst);
  default:
    return failf(c, "unsupported LLIR operation %d", (int)inst->op);
  }
}

static int lower_block_terminator(FuncCtx *c, const IrBlock *block) {
  char target_label[32];

  switch (block->term) {
  case IR_OPEN:
    return failf(c, "block has no terminator");
  case IR_RET:
    return emit_return(c, block->value);
  case IR_JMP:
    if (!block->target)
      return failf(c, "JMP has no target");
    if (block_label(c, block->target, target_label, sizeof target_label) != 0)
      return -1;
    if (emit_phi_copies(c, block, block->target) != 0)
      return -1;
    EMIT(c, x86_inst1(X86_JMP, x86_label(target_label)));
    return 0;
  case IR_JNZ: {
    char else_label[32];
    char yes_label[32];
    char no_label[32];
    IrType cond_type = block->value.type;
    X86Width width;

    if (!block->target || !block->otherwise)
      return failf(c, "JNZ has a missing target");
    if (cond_type != IR_W && cond_type != IR_L)
      return failf(c, "JNZ condition must be w/l, got %s",
                   type_name(cond_type));
    if (block_label(c, block->target, yes_label, sizeof yes_label) != 0 ||
        block_label(c, block->otherwise, no_label, sizeof no_label) != 0)
      return -1;
    if (fresh_label(c, else_label, sizeof else_label) != 0)
      return -1;
    width = cond_type == IR_W ? X86_WIDTH_32 : X86_WIDTH_64;
    if (load_gpr(c, X86_REG_RAX, width, block->value) != 0)
      return -1;
    EMIT(c, x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, width),
                      x86_reg(X86_REG_RAX, width)));
    EMIT(c, x86_inst_cc(X86_JCC, X86_CC_E, x86_label(else_label)));
    if (emit_phi_copies(c, block, block->target) != 0)
      return -1;
    EMIT(c, x86_inst1(X86_JMP, x86_label(yes_label)));
    if (define_label(c, else_label) != 0)
      return -1;
    if (emit_phi_copies(c, block, block->otherwise) != 0)
      return -1;
    EMIT(c, x86_inst1(X86_JMP, x86_label(no_label)));
    return 0;
  }
  default:
    return failf(c, "unsupported block terminator %d", (int)block->term);
  }
}

static void func_ctx_cleanup(FuncCtx *c) {
  free(c->slot_disp);
  free(c->alloc_rsp);
  free(c->has_alloc);
  free(c->phi_disp);
  free(c->blocks);
  memset(c, 0, sizeof *c);
}

static int prepare_function(FuncCtx *c, Lower *low, const IrFunction *fn,
                            X86Encoder *enc) {
  const IrBlock *block;
  size_t nblocks = 0;
  size_t max_stack_args = 0;
  size_t max_phi = 0;
  size_t temp_base = 0;
  size_t rsp_cursor;
  size_t scratch_rsp;
  size_t phi_base_rsp;
  size_t local_bytes;
  size_t i;
  char diag[160];
  X86Status status;

  memset(c, 0, sizeof *c);
  c->low = low;
  c->fn = fn;
  c->enc = enc;
  for (block = fn->first; block; block = ir_block_successor(block))
    nblocks++;
  if (nblocks == 0)
    return failf(c, "function has no basic blocks");
  c->blocks = qcc_calloc_array(nblocks, sizeof *c->blocks);
  if (!c->blocks)
    return failf(c, "out of memory allocating block table");
  c->nblocks = nblocks;
  i = 0;
  for (block = fn->first; block; block = ir_block_successor(block))
    c->blocks[i++] = block;

  c->ntemps = ir_temp_id_limit(fn);
  c->slot_disp = qcc_malloc_array(c->ntemps, sizeof *c->slot_disp);
  c->alloc_rsp = qcc_malloc_array(c->ntemps, sizeof *c->alloc_rsp);
  c->has_alloc = qcc_calloc_array(c->ntemps, sizeof *c->has_alloc);
  if (!c->slot_disp || !c->alloc_rsp || !c->has_alloc)
    return failf(c, "out of memory allocating temporary slots");

  if (qcc_size_mul(c->ntemps, 8u, &rsp_cursor) != 0)
    return failf(c, "frame local area size overflow");

  if (fn->variadic) {
    IrType named_types[X86_ABI_MAX_ARGS];
    const IrParam *param;
    X86CallPlan named_plan;
    size_t nparams = 0;
    for (param = fn->params; param; param = param->next) {
      if (nparams >= X86_ABI_MAX_ARGS)
        return failf(c, "variadic function has too many named parameters");
      named_types[nparams++] = param->type;
    }
    c->named_params = nparams;
    status = x86_abi_plan_call(low->abi, IR_VOID, named_types, nparams,
                               nparams, 0, &named_plan, diag, sizeof diag);
    if (status != X86_OK)
      return failf(c, "named parameter ABI plan failed: %s",
                   diag[0] ? diag : "invalid parameters");
    c->named_gp_regs = named_plan.gp_regs_used;
    c->named_xmm_regs = named_plan.xmm_regs_used;
    c->named_stack_bytes = named_plan.stack_arg_bytes;
  }
  if (fn->variadic && low->abi == X86_ABI_SYSV) {
    temp_base = X86_ABI_SYSV_VA_REG_SAVE_BYTES;
    if (size_add(rsp_cursor, temp_base, &rsp_cursor) != 0)
      return failf(c, "frame local area size overflow");
  }

  for (i = 0; i < nblocks; i++) {
    const IrInst *inst;
    size_t phis = 0;
    for (inst = c->blocks[i]->first; inst; inst = ir_inst_successor(inst)) {
      if (inst->op == IR_PHI)
        phis++;
      else if (inst->op == IR_ALLOC) {
        size_t id;
        size_t size;
        size_t aligned;
        size_t region;
        if (!inst->dest.temp)
          return failf(c, "alloc destination is not a temporary");
        id = ir_temp_id(inst->dest.temp);
        if (id >= c->ntemps)
          return failf(c, "alloc temporary id %zu is out of range", id);
        if (c->has_alloc[id])
          return failf(c, "temporary has more than one alloc");
        if (inst->b.imm <= 0 ||
            (uint64_t)inst->b.imm > (uint64_t)SIZE_MAX)
          return failf(c, "alloc has invalid size %" PRId64, inst->b.imm);
        size = (size_t)inst->b.imm;
        if (size > SIZE_MAX - 7u)
          return failf(c, "alloc size overflow");
        aligned = (size + 7u) & ~(size_t)7u;
        region = rsp_cursor;
        if (size_add(rsp_cursor, aligned, &rsp_cursor) != 0)
          return failf(c, "frame local area size overflow");
        c->alloc_rsp[id] = region;
        c->has_alloc[id] = 1;
      } else if (inst->op == IR_CALL) {
        X86CallPlan plan;
        if (plan_call_inst(c, inst, &plan) != 0)
          return -1;
        if (plan.stack_arg_bytes > max_stack_args)
          max_stack_args = plan.stack_arg_bytes;
      }
    }
    if (phis > max_phi)
      max_phi = phis;
  }
  c->max_phi = max_phi;
  scratch_rsp = rsp_cursor;
  if (rsp_cursor > SIZE_MAX - 8u)
    return failf(c, "frame local area size overflow");
  rsp_cursor += 8;
  phi_base_rsp = rsp_cursor;
  {
    size_t phi_bytes;
    if (qcc_size_mul(max_phi, 8u, &phi_bytes) != 0 ||
        size_add(rsp_cursor, phi_bytes, &rsp_cursor) != 0)
      return failf(c, "frame local area size overflow");
  }
  local_bytes = rsp_cursor;
  status = x86_abi_frame_layout(low->abi, local_bytes, max_stack_args, 0, 0,
                                &c->frame, diag, sizeof diag);
  if (status != X86_OK)
    return failf(c, "frame layout failed: %s",
                 diag[0] ? diag : "invalid frame");
  if (fn->variadic && low->abi == X86_ABI_SYSV) {
    if (local_offset_to_disp(c, 0, &c->va_save_disp) != 0)
      return -1;
  }
  for (i = 0; i < c->ntemps; i++) {
    size_t rsp_off;
    if (qcc_size_mul(i, 8u, &rsp_off) != 0 ||
        size_add(temp_base, rsp_off, &rsp_off) != 0)
      return failf(c, "frame slot offset overflow");
    if (local_offset_to_disp(c, rsp_off, &c->slot_disp[i]) != 0)
      return -1;
  }
  if (local_offset_to_disp(c, scratch_rsp, &c->scratch_disp) != 0)
    return -1;
  c->phi_disp = qcc_malloc_array(max_phi, sizeof *c->phi_disp);
  if (!c->phi_disp)
    return failf(c, "out of memory allocating phi slots");
  for (i = 0; i < max_phi; i++) {
    size_t rsp_off;
    if (qcc_size_mul(i, 8u, &rsp_off) != 0 ||
        size_add(phi_base_rsp, rsp_off, &rsp_off) != 0)
      return failf(c, "phi staging offset overflow");
    if (local_offset_to_disp(c, rsp_off, &c->phi_disp[i]) != 0)
      return -1;
  }
  return 0;
}

static int lower_function(Lower *low, const IrFunction *fn) {
  X86Encoder *enc = x86_encoder_new();
  FuncCtx ctx;
  size_t block_i;
  int rc = -1;

  memset(&ctx, 0, sizeof ctx);
  if (!enc) {
    lower_set_error("out of memory creating x86 encoder");
    return -1;
  }
  if (!fn->name || !*fn->name) {
    lower_set_error("function has an empty name");
    goto done;
  }
  if (prepare_function(&ctx, low, fn, enc) != 0)
    goto done;
  if (emit_prologue(&ctx) != 0)
    goto done;
  if (emit_variadic_prologue(&ctx) != 0)
    goto done;
  if (emit_param_copies(&ctx) != 0)
    goto done;
  for (block_i = 0; block_i < ctx.nblocks; block_i++) {
    const IrBlock *block = ctx.blocks[block_i];
    const IrInst *inst;
    char label[32];
    int n = snprintf(label, sizeof label, ".Lb%zu", block_i);
    if (n < 0 || (size_t)n >= sizeof label) {
      failf(&ctx, "internal block label overflow");
      goto done;
    }
    if (define_label(&ctx, label) != 0)
      goto done;
    for (inst = block->first; inst; inst = ir_inst_successor(inst)) {
      if (inst->op == IR_PHI)
        continue;
      if (lower_instruction(&ctx, inst) != 0)
        goto done;
    }
    if (lower_block_terminator(&ctx, block) != 0)
      goto done;
  }
  if (x86_encoder_finish(enc) != 0) {
    failf(&ctx, "encoder: %s", x86_encoder_error(enc));
    goto done;
  }
  {
    uint64_t fn_offset;
    size_t code_size = x86_encoder_code_size(enc);
    const uint8_t *code = x86_encoder_code(enc);
    size_t reloc_count = x86_encoder_reloc_count(enc);
    size_t r;
    X86SymbolBinding binding =
        fn->exported ? X86_SYMBOL_GLOBAL : X86_SYMBOL_LOCAL;

    if (section_align(low, X86_SECTION_TEXT, 16) != 0)
      goto done;
    if (current_section_size(low, X86_SECTION_TEXT, &fn_offset) != 0)
      goto done;
    if (section_append(low, X86_SECTION_TEXT, code, code_size) != 0)
      goto done;
    for (r = 0; r < reloc_count; r++) {
      const X86Reloc *rel = x86_encoder_reloc(enc, r);
      X86RelocKind kind;
      if (!rel) {
        lower_set_error("internal error: missing encoder relocation");
        goto done;
      }
      if (rel->kind == X86_RELOC_ABSOLUTE64)
        kind = X86_RELOC_ABS64;
      else if (rel->kind == X86_RELOC_PCREL32)
        kind = low->format == X86_OBJECT_ELF64 ? X86_RELOC_PLT32
                                               : X86_RELOC_PC32;
      else if (rel->kind == X86_RELOC_TPOFFSET32) {
        if (low->format != X86_OBJECT_ELF64) {
          lower_set_error("thread-local storage is not supported for COFF64 "
                          "targets");
          goto done;
        }
        kind = X86_RELOC_TPOFF32;
      } else {
        lower_set_error("internal error: unsupported encoder relocation kind");
        goto done;
      }
      if (pending_add(low, X86_SECTION_TEXT,
                      fn_offset + (uint64_t)rel->offset, kind, rel->symbol,
                      rel->addend) != 0)
        goto done;
    }
    if (define_symbol(low, fn->name, X86_SECTION_TEXT, fn_offset,
                      (uint64_t)code_size, X86_SYMBOL_FUNCTION,
                      binding) != 0)
      goto done;
  }
  rc = 0;
done:
  func_ctx_cleanup(&ctx);
  x86_encoder_free(enc);
  return rc;
}

static void lower_cleanup(Lower *low) {
  size_t i;

  for (i = 0; i < low->nsyms; i++)
    free(low->syms[i].name);
  free(low->syms);
  for (i = 0; i < low->npending; i++)
    free(low->pending[i].symbol);
  free(low->pending);
  low->syms = NULL;
  low->pending = NULL;
  low->nsyms = low->sym_cap = 0;
  low->npending = low->pending_cap = 0;
}

X86Object *x86_lower_module(const IrModule *module, const Target *target,
                            const char **error) {
  Lower low;
  const IrFunction *fn;
  X86Object *result;

  memset(&low, 0, sizeof low);
  lower_error_text[0] = '\0';
  if (error)
    *error = NULL;
  if (!module) {
    lower_set_error("module is NULL");
    goto fail;
  }
  if (!target) {
    lower_set_error("target is NULL");
    goto fail;
  }
  if (target_abi_config(target, &low.abi, &low.format) != 0)
    goto fail;
  low.module = module;
  low.target = target;
  low.obj = x86_object_new(low.format);
  if (!low.obj) {
    lower_set_error("cannot create %s object",
                    low.format == X86_OBJECT_ELF64 ? "ELF64" : "COFF64");
    goto fail;
  }
  if (emit_data_objects(&low) != 0)
    goto fail;
  for (fn = module->first; fn; fn = ir_func_successor(fn)) {
    if (lower_function(&low, fn) != 0)
      goto fail;
  }
  if (module->asm_first) {
    const char *asm_err = NULL;
    uint64_t text_size;

    if (current_section_size(&low, X86_SECTION_TEXT, &text_size) != 0)
      goto fail;
    if (x86_assemble_helpers_at(low.obj, module, text_size, NULL,
                                &asm_err) != 0) {
      lower_set_error("%s", asm_err ? asm_err : "inline assembly failed");
      goto fail;
    }
  }
  if (resolve_pending_relocs(&low) != 0)
    goto fail;
  result = low.obj;
  low.obj = NULL;
  lower_cleanup(&low);
  return result;

fail:
  if (low.obj)
    x86_object_free(low.obj);
  lower_cleanup(&low);
  if (error)
    *error = lower_error_text[0] ? lower_error_text : "x86 lowering failed";
  return NULL;
}
