#include "qcc/x86_object.h"

#include "qcc/alloc.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ELF_EHDR_SIZE 64u
#define ELF_SHDR_SIZE 64u
#define ELF_SYM_SIZE 24u
#define ELF_RELA_SIZE 24u

#define ELF_ET_REL 1u
#define ELF_EM_X86_64 62u
#define ELF_SHT_NULL 0u
#define ELF_SHT_PROGBITS 1u
#define ELF_SHT_SYMTAB 2u
#define ELF_SHT_STRTAB 3u
#define ELF_SHT_RELA 4u
#define ELF_SHT_NOBITS 8u
#define ELF_SHF_WRITE 0x1u
#define ELF_SHF_ALLOC 0x2u
#define ELF_SHF_EXECINSTR 0x4u
#define ELF_SHF_INFO_LINK 0x40u
#define ELF_SHF_TLS 0x400u
#define ELF_STB_LOCAL 0u
#define ELF_STB_GLOBAL 1u
#define ELF_STT_NOTYPE 0u
#define ELF_STT_OBJECT 1u
#define ELF_STT_FUNC 2u
#define ELF_STT_SECTION 3u
#define ELF_STT_TLS 6u
#define ELF_R_X86_64_64 1u
#define ELF_R_X86_64_PC32 2u
#define ELF_R_X86_64_PLT32 4u
#define ELF_R_X86_64_TPOFF32 23u

#define COFF_MACHINE_AMD64 0x8664u
#define COFF_SECTION_HEADER_SIZE 40u
#define COFF_SYMBOL_SIZE 18u
#define COFF_RELOC_SIZE 10u
#define COFF_SECTION_SYMBOLS 4u
#define COFF_SECTION_SLOTS (COFF_SECTION_SYMBOLS * 2u)
#define COFF_SCN_CNT_CODE 0x00000020u
#define COFF_SCN_CNT_INITIALIZED_DATA 0x00000040u
#define COFF_SCN_CNT_UNINITIALIZED_DATA 0x00000080u
#define COFF_SCN_ALIGN_MASK 0x00f00000u
#define COFF_SCN_MEM_EXECUTE 0x20000000u
#define COFF_SCN_MEM_READ 0x40000000u
#define COFF_SCN_MEM_WRITE 0x80000000u
#define COFF_SYM_CLASS_EXTERNAL 2u
#define COFF_SYM_CLASS_STATIC 3u
#define COFF_SYM_TYPE_FUNCTION 0x0020u
#define COFF_REL_AMD64_ADDR64 1u
#define COFF_REL_AMD64_REL32 4u

#define X86_MAX_ALIGNMENT 8192u
#define X86_ERROR_SIZE 256u

typedef struct {
  uint64_t offset;
  int64_t addend;
  X86RelocKind kind;
  X86Section target_section;
  uint32_t target_symbol;
  bool section_target;
} Reloc;

typedef struct {
  uint8_t *data;
  uint64_t size;
  uint64_t align;
  size_t cap;
  X86SectionFlags flags;
  Reloc *relocs;
  size_t reloc_count;
  size_t reloc_cap;
} Section;

typedef struct {
  char *name;
  X86Section section;
  uint64_t offset;
  uint64_t size;
  X86SymbolKind kind;
  X86SymbolBinding binding;
  bool defined;
} Symbol;

struct X86Object {
  X86ObjectFormat format;
  Section sections[X86_SECTION_COUNT];
  Symbol *symbols;
  size_t symbol_count;
  size_t symbol_cap;
  char error[X86_ERROR_SIZE];
};

typedef struct {
  uint8_t *data;
  size_t size;
  size_t cap;
} ByteBuf;

static void set_error(X86Object *obj, const char *fmt, ...) {
  va_list ap;

  if (!obj || obj->error[0] != '\0')
    return;
  va_start(ap, fmt);
  vsnprintf(obj->error, sizeof obj->error, fmt, ap);
  va_end(ap);
  obj->error[sizeof obj->error - 1] = '\0';
}

static int object_writable(const X86Object *obj) {
  return obj && obj->error[0] == '\0';
}

static int section_valid(X86Section section) {
  return (unsigned)section < (unsigned)X86_SECTION_COUNT;
}

static int section_is_tls(X86Section section) {
  return section == X86_SECTION_TDATA || section == X86_SECTION_TBSS;
}

static int section_is_nobits(X86Section section) {
  return section == X86_SECTION_BSS || section == X86_SECTION_TBSS;
}

static int alignment_valid(uint64_t alignment) {
  return alignment != 0 && alignment <= X86_MAX_ALIGNMENT &&
         (alignment & (alignment - 1)) == 0;
}

static int flags_valid(X86Section section, X86SectionFlags flags) {
  const X86SectionFlags known = X86_SECTION_FLAG_ALLOC |
                                X86_SECTION_FLAG_WRITE |
                                X86_SECTION_FLAG_EXEC |
                                X86_SECTION_FLAG_CODE |
                                X86_SECTION_FLAG_TLS;
  if ((flags & ~known) != 0)
    return 0;
  if (section_is_nobits(section) &&
      (flags & (X86_SECTION_FLAG_EXEC | X86_SECTION_FLAG_CODE)) != 0)
    return 0;
  if (section_is_tls(section) &&
      (flags & X86_SECTION_FLAG_TLS) == 0)
    return 0;
  if (!section_is_tls(section) &&
      (flags & X86_SECTION_FLAG_TLS) != 0)
    return 0;
  return 1;
}

static int align_up_u64(uint64_t value, uint64_t alignment, uint64_t *out) {
  uint64_t mask = alignment - 1;
  if (value > UINT64_MAX - mask)
    return -1;
  *out = (value + mask) & ~mask;
  return 0;
}

static int reloc_kind_valid(X86RelocKind kind) {
  return kind == X86_RELOC_ABS64 || kind == X86_RELOC_PC32 ||
         kind == X86_RELOC_PLT32 || kind == X86_RELOC_TPOFF32;
}

static uint64_t reloc_width(X86RelocKind kind) {
  return kind == X86_RELOC_ABS64 ? 8u : 4u;
}

static int reloc_kind_supported(X86ObjectFormat format, X86RelocKind kind) {
  if (format == X86_OBJECT_COFF64)
    return kind == X86_RELOC_ABS64 || kind == X86_RELOC_PC32;
  return 1;
}

static int coff_addend_valid(X86RelocKind kind, int64_t addend) {
  if (kind != X86_RELOC_PC32)
    return 1;
  return addend >= (int64_t)INT32_MIN - 4 &&
         addend <= (int64_t)INT32_MAX - 4;
}

static void wr16(uint8_t *p, uint16_t value) {
  p[0] = (uint8_t)(value & 0xffu);
  p[1] = (uint8_t)((value >> 8) & 0xffu);
}

static void wr32(uint8_t *p, uint32_t value) {
  p[0] = (uint8_t)(value & 0xffu);
  p[1] = (uint8_t)((value >> 8) & 0xffu);
  p[2] = (uint8_t)((value >> 16) & 0xffu);
  p[3] = (uint8_t)((value >> 24) & 0xffu);
}

static void wr64(uint8_t *p, uint64_t value) {
  wr32(p, (uint32_t)(value & 0xffffffffu));
  wr32(p + 4, (uint32_t)(value >> 32));
}

static void buf_free(ByteBuf *buf) {
  free(buf->data);
  buf->data = NULL;
  buf->size = 0;
  buf->cap = 0;
}

static int buf_reserve(X86Object *obj, ByteBuf *buf, size_t extra) {
  size_t needed;
  size_t cap;
  uint8_t *data;

  if (qcc_size_add(buf->size, extra, &needed) != 0) {
    set_error(obj, "buffer size overflow");
    return -1;
  }
  if (needed <= buf->cap)
    return 0;
  cap = buf->cap != 0 ? buf->cap : 256u;
  while (cap < needed) {
    if (cap > SIZE_MAX / 2) {
      cap = needed;
      break;
    }
    cap *= 2;
  }
  data = qcc_realloc_array(buf->data, cap, 1);
  if (!data) {
    set_error(obj, "out of memory");
    return -1;
  }
  buf->data = data;
  buf->cap = cap;
  return 0;
}

static int buf_append(X86Object *obj, ByteBuf *buf, const void *data,
                      size_t size) {
  if (size == 0)
    return 0;
  if (!data) {
    set_error(obj, "null data for non-empty buffer append");
    return -1;
  }
  if (buf_reserve(obj, buf, size) != 0)
    return -1;
  memcpy(buf->data + buf->size, data, size);
  buf->size += size;
  return 0;
}

static int buf_zeros(X86Object *obj, ByteBuf *buf, size_t size) {
  if (size == 0)
    return 0;
  if (buf_reserve(obj, buf, size) != 0)
    return -1;
  memset(buf->data + buf->size, 0, size);
  buf->size += size;
  return 0;
}

static int name_table_add(X86Object *obj, ByteBuf *table, const char *name,
                          uint32_t *out_offset) {
  size_t len = strlen(name);

  if (table->size > (size_t)UINT32_MAX ||
      len == SIZE_MAX || len + 1 > (size_t)UINT32_MAX ||
      table->size > (size_t)UINT32_MAX - (len + 1)) {
    set_error(obj, "string table exceeds 32-bit offset limit");
    return -1;
  }
  *out_offset = (uint32_t)table->size;
  return buf_append(obj, table, name, len + 1);
}

X86Object *x86_object_new(X86ObjectFormat format) {
  static const X86SectionFlags default_flags[X86_SECTION_COUNT] = {
      X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_EXEC | X86_SECTION_FLAG_CODE,
      X86_SECTION_FLAG_ALLOC,
      X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE,
      X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE,
      X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE |
          X86_SECTION_FLAG_TLS,
      X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE |
          X86_SECTION_FLAG_TLS,
  };
  X86Object *obj;
  unsigned i;

  if (format != X86_OBJECT_ELF64 && format != X86_OBJECT_COFF64)
    return NULL;
  obj = calloc(1, sizeof *obj);
  if (!obj)
    return NULL;
  obj->format = format;
  for (i = 0; i < (unsigned)X86_SECTION_COUNT; i++) {
    obj->sections[i].flags = default_flags[i];
    obj->sections[i].align = 1;
  }
  return obj;
}

void x86_object_free(X86Object *obj) {
  unsigned i;
  size_t j;

  if (!obj)
    return;
  for (i = 0; i < (unsigned)X86_SECTION_COUNT; i++) {
    free(obj->sections[i].data);
    free(obj->sections[i].relocs);
  }
  for (j = 0; j < obj->symbol_count; j++)
    free(obj->symbols[j].name);
  free(obj->symbols);
  free(obj);
}

const char *x86_object_error(const X86Object *obj) {
  if (!obj)
    return "invalid null object";
  return obj->error[0] != '\0' ? obj->error : NULL;
}

static int section_grow(X86Object *obj, Section *sec, size_t needed) {
  size_t cap;
  uint8_t *data;

  if (needed <= sec->cap)
    return 0;
  cap = sec->cap != 0 ? sec->cap : 64u;
  while (cap < needed) {
    if (cap > SIZE_MAX / 2) {
      cap = needed;
      break;
    }
    cap *= 2;
  }
  data = qcc_realloc_array(sec->data, cap, 1);
  if (!data) {
    set_error(obj, "out of memory");
    return -1;
  }
  sec->data = data;
  sec->cap = cap;
  return 0;
}

static int reserve_section(X86Object *obj, X86Section section, Section *sec,
                           uint64_t count) {
  size_t add;
  size_t new_size;

  if (section_is_nobits(section)) {
    if (count > UINT64_MAX - sec->size) {
      set_error(obj, "section size overflow");
      return -1;
    }
    sec->size += count;
    return 0;
  }
  if (count > (uint64_t)SIZE_MAX) {
    set_error(obj, "section size exceeds host address space");
    return -1;
  }
  add = (size_t)count;
  if (sec->size > (uint64_t)SIZE_MAX ||
      qcc_size_add((size_t)sec->size, add, &new_size) != 0) {
    set_error(obj, "section size overflow");
    return -1;
  }
  if (section_grow(obj, sec, new_size) != 0)
    return -1;
  if (add != 0)
    memset(sec->data + (size_t)sec->size, 0, add);
  sec->size = (uint64_t)new_size;
  return 0;
}

int x86_object_section_append(X86Object *obj, X86Section section,
                              const void *data, size_t size) {
  Section *sec;
  size_t old_size;
  const uint8_t *bytes = data;

  if (!object_writable(obj))
    return -1;
  if (!section_valid(section)) {
    set_error(obj, "invalid section index %u", (unsigned)section);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && section_is_tls(section)) {
    set_error(obj, "COFF does not support TLS sections");
    return -1;
  }
  if (size == 0)
    return 0;
  if (!data) {
    set_error(obj, "null data for non-empty section append");
    return -1;
  }
  sec = &obj->sections[section];
  if (section_is_nobits(section)) {
    size_t i;
    for (i = 0; i < size; i++) {
      if (bytes[i] != 0) {
        set_error(obj, "cannot append nonzero bytes to .bss or .tbss");
        return -1;
      }
    }
    return reserve_section(obj, section, sec, (uint64_t)size);
  }
  old_size = (size_t)sec->size;
  if (reserve_section(obj, section, sec, (uint64_t)size) != 0)
    return -1;
  memcpy(sec->data + old_size, data, size);
  return 0;
}

int x86_object_section_reserve(X86Object *obj, X86Section section,
                               uint64_t size) {
  if (!object_writable(obj))
    return -1;
  if (!section_valid(section)) {
    set_error(obj, "invalid section index %u", (unsigned)section);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && section_is_tls(section)) {
    set_error(obj, "COFF does not support TLS sections");
    return -1;
  }
  return reserve_section(obj, section, &obj->sections[section], size);
}

int x86_object_section_align(X86Object *obj, X86Section section,
                             uint64_t alignment) {
  Section *sec;
  uint64_t aligned;

  if (!object_writable(obj))
    return -1;
  if (!section_valid(section)) {
    set_error(obj, "invalid section index %u", (unsigned)section);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && section_is_tls(section)) {
    set_error(obj, "COFF does not support TLS sections");
    return -1;
  }
  if (!alignment_valid(alignment)) {
    set_error(obj, "section alignment must be a power of two in [1, 8192]");
    return -1;
  }
  sec = &obj->sections[section];
  if (align_up_u64(sec->size, alignment, &aligned) != 0) {
    set_error(obj, "section alignment overflow");
    return -1;
  }
  if (reserve_section(obj, section, sec, aligned - sec->size) != 0)
    return -1;
  if (alignment > sec->align)
    sec->align = alignment;
  return 0;
}

int x86_object_section_set_flags(X86Object *obj, X86Section section,
                                 X86SectionFlags flags) {
  if (!object_writable(obj))
    return -1;
  if (!section_valid(section)) {
    set_error(obj, "invalid section index %u", (unsigned)section);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && section_is_tls(section)) {
    set_error(obj, "COFF does not support TLS sections");
    return -1;
  }
  if (!flags_valid(section, flags)) {
    set_error(obj, "invalid section flags 0x%lx for section %u",
              (unsigned long)flags, (unsigned)section);
    return -1;
  }
  obj->sections[section].flags = flags;
  return 0;
}

int x86_object_section_size(const X86Object *obj, X86Section section,
                            uint64_t *out_size) {
  if (!obj || !out_size || !section_valid(section))
    return -1;
  *out_size = obj->sections[section].size;
  return 0;
}

static char *copy_symbol_name(X86Object *obj, const char *name) {
  size_t len;
  char *copy;

  if (!name || name[0] == '\0') {
    set_error(obj, "symbol name must be non-empty");
    return NULL;
  }
  len = strlen(name);
  if (len == SIZE_MAX) {
    set_error(obj, "symbol name too long");
    return NULL;
  }
  copy = qcc_malloc_array(len + 1, 1);
  if (!copy) {
    set_error(obj, "out of memory");
    return NULL;
  }
  memcpy(copy, name, len + 1);
  return copy;
}

static int reserve_symbol_slot(X86Object *obj) {
  size_t cap;
  Symbol *symbols;

  if (obj->symbol_count >= (size_t)UINT32_MAX) {
    set_error(obj, "too many symbols");
    return -1;
  }
  if (obj->symbol_count < obj->symbol_cap)
    return 0;
  cap = obj->symbol_cap != 0 ? obj->symbol_cap : 16u;
  while (cap <= obj->symbol_count) {
    if (cap > SIZE_MAX / 2) {
      cap = obj->symbol_count + 1;
      break;
    }
    cap *= 2;
  }
  symbols = qcc_realloc_array(obj->symbols, cap, sizeof *symbols);
  if (!symbols) {
    set_error(obj, "out of memory");
    return -1;
  }
  obj->symbols = symbols;
  obj->symbol_cap = cap;
  return 0;
}

int x86_object_add_symbol(X86Object *obj, const char *name,
                          X86Section section, uint64_t offset, uint64_t size,
                          X86SymbolKind kind, X86SymbolBinding binding,
                          X86SymbolId *out_id) {
  Symbol *sym;
  char *copy;
  uint32_t id;

  if (!object_writable(obj))
    return -1;
  if (!name || name[0] == '\0') {
    set_error(obj, "symbol name must be non-empty");
    return -1;
  }
  if (!section_valid(section)) {
    set_error(obj, "invalid symbol section index %u", (unsigned)section);
    return -1;
  }
  if (kind != X86_SYMBOL_DATA && kind != X86_SYMBOL_FUNCTION &&
      kind != X86_SYMBOL_TLS) {
    set_error(obj, "invalid symbol kind %u", (unsigned)kind);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && kind == X86_SYMBOL_TLS) {
    set_error(obj, "COFF does not support TLS symbols");
    return -1;
  }
  if ((kind == X86_SYMBOL_TLS) != section_is_tls(section)) {
    set_error(obj, kind == X86_SYMBOL_TLS
                       ? "TLS symbol must be in a TLS section"
                       : "non-TLS symbol cannot be in a TLS section");
    return -1;
  }
  if (binding != X86_SYMBOL_LOCAL && binding != X86_SYMBOL_GLOBAL) {
    set_error(obj, "invalid symbol binding %u", (unsigned)binding);
    return -1;
  }
  if (size > UINT64_MAX - offset) {
    set_error(obj, "symbol range overflows 64 bits");
    return -1;
  }
  if (reserve_symbol_slot(obj) != 0)
    return -1;
  copy = copy_symbol_name(obj, name);
  if (!copy)
    return -1;
  id = (uint32_t)obj->symbol_count;
  sym = &obj->symbols[obj->symbol_count++];
  sym->name = copy;
  sym->section = section;
  sym->offset = offset;
  sym->size = size;
  sym->kind = kind;
  sym->binding = binding;
  sym->defined = true;
  if (out_id)
    *out_id = id;
  return 0;
}

static int add_undefined_common(X86Object *obj, const char *name,
                                X86SymbolKind kind, X86SymbolId *out_id) {
  Symbol *sym;
  char *copy;
  uint32_t id;

  if (!object_writable(obj))
    return -1;
  if (!name || name[0] == '\0') {
    set_error(obj, "symbol name must be non-empty");
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && kind == X86_SYMBOL_TLS) {
    set_error(obj, "COFF does not support TLS symbols");
    return -1;
  }
  if (reserve_symbol_slot(obj) != 0)
    return -1;
  copy = copy_symbol_name(obj, name);
  if (!copy)
    return -1;
  id = (uint32_t)obj->symbol_count;
  sym = &obj->symbols[obj->symbol_count++];
  sym->name = copy;
  sym->section = X86_SECTION_COUNT;
  sym->offset = 0;
  sym->size = 0;
  sym->kind = kind;
  sym->binding = X86_SYMBOL_GLOBAL;
  sym->defined = false;
  if (out_id)
    *out_id = id;
  return 0;
}

int x86_object_add_undefined(X86Object *obj, const char *name,
                             X86SymbolId *out_id) {
  return add_undefined_common(obj, name, X86_SYMBOL_DATA, out_id);
}

int x86_object_add_undefined_tls(X86Object *obj, const char *name,
                                 X86SymbolId *out_id) {
  return add_undefined_common(obj, name, X86_SYMBOL_TLS, out_id);
}

int x86_object_find_symbol(const X86Object *obj, const char *name,
                           X86SymbolId *out_id) {
  size_t i;

  if (!obj || !name || !*name || !out_id)
    return -1;
  for (i = 0; i < obj->symbol_count; i++) {
    if (obj->symbols[i].defined &&
        strcmp(obj->symbols[i].name, name) == 0) {
      *out_id = (X86SymbolId)i;
      return 0;
    }
  }
  return 1;
}

static int reserve_reloc_slot(X86Object *obj, Section *sec) {
  size_t cap;
  Reloc *relocs;

  if (sec->reloc_count < sec->reloc_cap)
    return 0;
  cap = sec->reloc_cap != 0 ? sec->reloc_cap : 8u;
  while (cap <= sec->reloc_count) {
    if (cap > SIZE_MAX / 2) {
      cap = sec->reloc_count + 1;
      break;
    }
    cap *= 2;
  }
  relocs = qcc_realloc_array(sec->relocs, cap, sizeof *relocs);
  if (!relocs) {
    set_error(obj, "out of memory");
    return -1;
  }
  sec->relocs = relocs;
  sec->reloc_cap = cap;
  return 0;
}

static int add_reloc_common(X86Object *obj, X86Section section,
                            uint64_t offset, X86RelocKind kind,
                            bool section_target, uint32_t target_symbol,
                            X86Section target_section, int64_t addend) {
  Section *sec;
  uint64_t width;
  size_t i;
  Reloc *reloc;

  if (!object_writable(obj))
    return -1;
  if (!section_valid(section)) {
    set_error(obj, "invalid section index %u", (unsigned)section);
    return -1;
  }
  if (section_is_nobits(section)) {
    set_error(obj, "relocations are not allowed in .bss or .tbss");
    return -1;
  }
  if (!reloc_kind_valid(kind)) {
    set_error(obj, "invalid relocation kind %u", (unsigned)kind);
    return -1;
  }
  if (!reloc_kind_supported(obj->format, kind)) {
    set_error(obj, obj->format == X86_OBJECT_COFF64 &&
                       kind == X86_RELOC_PLT32
                   ? "COFF does not support PLT32 relocations"
                   : "COFF does not support TPOFF32 relocations");
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 &&
      !coff_addend_valid(kind, addend)) {
    set_error(obj, "COFF PC32 addend out of 32-bit field range");
    return -1;
  }
  sec = &obj->sections[section];
  width = reloc_width(kind);
  if (offset > sec->size || sec->size - offset < width) {
    set_error(obj, "relocation field extends past end of section");
    return -1;
  }
  if (section_target) {
    if (!section_valid(target_section)) {
      set_error(obj, "invalid relocation target section %u",
                (unsigned)target_section);
      return -1;
    }
    if (obj->format == X86_OBJECT_COFF64 && section_is_tls(target_section)) {
      set_error(obj, "COFF does not support TLS sections");
      return -1;
    }
  } else if ((size_t)target_symbol >= obj->symbol_count) {
    set_error(obj, "invalid relocation target symbol %lu",
              (unsigned long)target_symbol);
    return -1;
  }
  if (obj->format == X86_OBJECT_COFF64 && sec->reloc_count >= UINT16_MAX) {
    set_error(obj, "too many COFF relocations in one section");
    return -1;
  }
  for (i = 0; i < sec->reloc_count; i++) {
    const Reloc *other = &sec->relocs[i];
    uint64_t other_width = reloc_width(other->kind);
    if (offset < other->offset + other_width &&
        other->offset < offset + width) {
      set_error(obj, "overlapping relocation fields");
      return -1;
    }
  }
  if (reserve_reloc_slot(obj, sec) != 0)
    return -1;
  reloc = &sec->relocs[sec->reloc_count++];
  reloc->offset = offset;
  reloc->addend = addend;
  reloc->kind = kind;
  reloc->target_section = target_section;
  reloc->target_symbol = target_symbol;
  reloc->section_target = section_target;
  return 0;
}

int x86_object_add_reloc(X86Object *obj, X86Section section, uint64_t offset,
                         X86RelocKind kind, X86SymbolId target, int64_t addend) {
  return add_reloc_common(obj, section, offset, kind, false, target,
                          X86_SECTION_COUNT, addend);
}

int x86_object_add_section_reloc(X86Object *obj, X86Section section,
                                 uint64_t offset, X86RelocKind kind,
                                 X86Section target_section, int64_t addend) {
  return add_reloc_common(obj, section, offset, kind, true, 0, target_section,
                          addend);
}

static int validate_object(X86Object *obj) {
  unsigned s;
  size_t i;

  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    const Section *sec = &obj->sections[s];
    if (!alignment_valid(sec->align)) {
      set_error(obj, "invalid stored alignment for section %u", s);
      return -1;
    }
    if (!flags_valid((X86Section)s, sec->flags)) {
      set_error(obj, "invalid stored flags for section %u", s);
      return -1;
    }
    if (section_is_nobits((X86Section)s) && sec->reloc_count != 0) {
      set_error(obj, "relocations are not allowed in .bss or .tbss");
      return -1;
    }
    if (obj->format == X86_OBJECT_COFF64 && section_is_tls((X86Section)s) &&
        (sec->size != 0 || sec->reloc_count != 0)) {
      set_error(obj, "COFF does not support TLS sections");
      return -1;
    }
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      uint64_t width;
      if (!reloc_kind_valid(reloc->kind) ||
          !reloc_kind_supported(obj->format, reloc->kind)) {
        set_error(obj, "invalid stored relocation kind");
        return -1;
      }
      if (obj->format == X86_OBJECT_COFF64 &&
          !coff_addend_valid(reloc->kind, reloc->addend)) {
        set_error(obj, "COFF PC32 addend out of 32-bit field range");
        return -1;
      }
      width = reloc_width(reloc->kind);
      if (reloc->offset > sec->size ||
          sec->size - reloc->offset < width) {
        set_error(obj, "relocation field extends past end of section");
        return -1;
      }
      if (reloc->section_target) {
        if (!section_valid(reloc->target_section) ||
            (obj->format == X86_OBJECT_COFF64 &&
             section_is_tls(reloc->target_section))) {
          set_error(obj, "invalid relocation target section");
          return -1;
        }
      } else if ((size_t)reloc->target_symbol >= obj->symbol_count) {
        set_error(obj, "invalid relocation target symbol");
        return -1;
      }
    }
  }
  for (i = 0; i < obj->symbol_count; i++) {
    const Symbol *sym = &obj->symbols[i];
    if (!sym->name || sym->name[0] == '\0') {
      set_error(obj, "invalid stored symbol name");
      return -1;
    }
    if (sym->defined) {
      const Section *sec;
      if (!section_valid(sym->section) ||
          (sym->binding != X86_SYMBOL_LOCAL &&
           sym->binding != X86_SYMBOL_GLOBAL) ||
          (sym->kind != X86_SYMBOL_DATA &&
           sym->kind != X86_SYMBOL_FUNCTION &&
           sym->kind != X86_SYMBOL_TLS) ||
          ((sym->kind == X86_SYMBOL_TLS) !=
           section_is_tls(sym->section)) ||
          (obj->format == X86_OBJECT_COFF64 &&
           sym->kind == X86_SYMBOL_TLS)) {
        set_error(obj, "invalid defined symbol");
        return -1;
      }
      sec = &obj->sections[sym->section];
      if (sym->offset > sec->size || sym->size > sec->size - sym->offset) {
        set_error(obj, "symbol '%s' lies outside its section", sym->name);
        return -1;
      }
    } else if (sym->binding != X86_SYMBOL_GLOBAL ||
               (obj->format == X86_OBJECT_COFF64 &&
                sym->kind == X86_SYMBOL_TLS)) {
      set_error(obj, "undefined symbol '%s' must be global", sym->name);
      return -1;
    }
  }
  return 0;
}

static int write_buffer(X86Object *obj, const char *path, const uint8_t *data,
                        size_t size) {
  FILE *file;
  int saved_errno;

  file = fopen(path, "wb");
  if (!file) {
    set_error(obj, "cannot open '%s' for writing: %s", path, strerror(errno));
    return -1;
  }
  if (size != 0 && fwrite(data, 1, size, file) != size) {
    saved_errno = errno;
    fclose(file);
    remove(path);
    set_error(obj, "failed to write '%s': %s", path, strerror(saved_errno));
    return -1;
  }
  if (fclose(file) != 0) {
    saved_errno = errno;
    remove(path);
    set_error(obj, "failed to close '%s': %s", path, strerror(saved_errno));
    return -1;
  }
  return 0;
}

typedef struct {
  uint32_t name_off;
  uint32_t type;
  uint64_t flags;
  uint64_t offset;
  uint64_t size;
  uint32_t link;
  uint32_t info;
  uint64_t addralign;
  uint64_t entsize;
} ElfSecOut;

typedef struct {
  uint32_t name_off;
  uint8_t info;
  uint16_t shndx;
  uint64_t value;
  uint64_t size;
} ElfSymOut;

static uint64_t elf_section_flags(X86SectionFlags flags) {
  uint64_t result = 0;
  if (flags & X86_SECTION_FLAG_ALLOC)
    result |= ELF_SHF_ALLOC;
  if (flags & X86_SECTION_FLAG_WRITE)
    result |= ELF_SHF_WRITE;
  if (flags & X86_SECTION_FLAG_EXEC)
    result |= ELF_SHF_EXECINSTR;
  if (flags & X86_SECTION_FLAG_TLS)
    result |= ELF_SHF_TLS;
  return result;
}

static uint8_t elf_symbol_info(X86SymbolBinding binding,
                               X86SymbolKind kind) {
  uint8_t bind = binding == X86_SYMBOL_GLOBAL ? ELF_STB_GLOBAL : ELF_STB_LOCAL;
  uint8_t type = kind == X86_SYMBOL_FUNCTION ? ELF_STT_FUNC
                 : kind == X86_SYMBOL_TLS  ? ELF_STT_TLS
                                            : ELF_STT_OBJECT;
  return (uint8_t)((bind << 4) | type);
}

static uint32_t elf_reloc_type(X86RelocKind kind) {
  if (kind == X86_RELOC_ABS64)
    return ELF_R_X86_64_64;
  if (kind == X86_RELOC_PC32)
    return ELF_R_X86_64_PC32;
  if (kind == X86_RELOC_TPOFF32)
    return ELF_R_X86_64_TPOFF32;
  return ELF_R_X86_64_PLT32;
}

static int layout_align(X86Object *obj, uint64_t *offset, uint64_t alignment) {
  uint64_t aligned;

  if (align_up_u64(*offset, alignment, &aligned) != 0 ||
      aligned > (uint64_t)SIZE_MAX) {
    set_error(obj, "object layout overflow");
    return -1;
  }
  *offset = aligned;
  return 0;
}

static int layout_advance(X86Object *obj, uint64_t *offset, uint64_t size) {
  if (size > UINT64_MAX - *offset ||
      *offset + size > (uint64_t)SIZE_MAX) {
    set_error(obj, "object exceeds host address space");
    return -1;
  }
  *offset += size;
  return 0;
}

static int write_elf(X86Object *obj, const char *path) {
  static const char *const section_names[X86_SECTION_COUNT] = {
      ".text", ".rodata", ".data", ".bss", ".tdata", ".tbss"};
  static const char *const rela_names[X86_SECTION_COUNT] = {
      ".rela.text", ".rela.rodata", ".rela.data", NULL,
      ".rela.tdata", NULL};
  ElfSecOut sh[16];
  ElfSymOut *syms = NULL;
  uint32_t *sym_map = NULL;
  uint32_t rela_index[X86_SECTION_COUNT];
  uint32_t sec_sym[X86_SECTION_COUNT];
  bool need_sec_sym[X86_SECTION_COUNT];
  ByteBuf strtab = {0};
  ByteBuf shstrtab = {0};
  ByteBuf file = {0};
  uint64_t offset;
  uint64_t shoff;
  size_t sym_count;
  uint32_t next_index;
  uint32_t symtab_index;
  uint32_t strtab_index;
  uint32_t shstrtab_index;
  uint32_t sec_count;
  uint32_t first_global;
  uint32_t sym_index;
  unsigned s;
  size_t i;
  int rc = -1;

  memset(sh, 0, sizeof sh);
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    rela_index[s] = 0;
    sec_sym[s] = UINT32_MAX;
    need_sec_sym[s] = false;
  }
  next_index = 1 + (uint32_t)X86_SECTION_COUNT;
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    if (rela_names[s] != NULL && obj->sections[s].reloc_count != 0)
      rela_index[s] = next_index++;
  }
  symtab_index = next_index++;
  strtab_index = next_index++;
  shstrtab_index = next_index++;
  sec_count = next_index;
  if (sec_count > 16 || sec_count > UINT16_MAX ||
      shstrtab_index > UINT16_MAX) {
    set_error(obj, "too many ELF sections");
    goto done;
  }

  if (buf_append(obj, &shstrtab, "", 1) != 0)
    goto done;
  if (buf_append(obj, &strtab, "", 1) != 0)
    goto done;

  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    const Section *sec = &obj->sections[s];
    ElfSecOut *out = &sh[s + 1];
    out->type = section_is_nobits((X86Section)s) ? ELF_SHT_NOBITS
                                                 : ELF_SHT_PROGBITS;
    out->flags = elf_section_flags(sec->flags);
    out->size = sec->size;
    out->addralign = sec->align;
    if (name_table_add(obj, &shstrtab, section_names[s], &out->name_off) != 0)
      goto done;
  }
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    ElfSecOut *out;
    const Section *sec;
    if (rela_index[s] == 0)
      continue;
    sec = &obj->sections[s];
    if (sec->reloc_count > UINT64_MAX / ELF_RELA_SIZE) {
      set_error(obj, "too many relocations");
      goto done;
    }
    out = &sh[rela_index[s]];
    out->type = ELF_SHT_RELA;
    out->flags = ELF_SHF_INFO_LINK;
    out->size = (uint64_t)sec->reloc_count * ELF_RELA_SIZE;
    out->link = symtab_index;
    out->info = s + 1;
    out->addralign = 8;
    out->entsize = ELF_RELA_SIZE;
    if (name_table_add(obj, &shstrtab, rela_names[s], &out->name_off) != 0)
      goto done;
  }
  sh[symtab_index].type = ELF_SHT_SYMTAB;
  sh[symtab_index].link = strtab_index;
  sh[symtab_index].addralign = 8;
  sh[symtab_index].entsize = ELF_SYM_SIZE;
  if (name_table_add(obj, &shstrtab, ".symtab",
                     &sh[symtab_index].name_off) != 0)
    goto done;
  sh[strtab_index].type = ELF_SHT_STRTAB;
  sh[strtab_index].addralign = 1;
  if (name_table_add(obj, &shstrtab, ".strtab",
                     &sh[strtab_index].name_off) != 0)
    goto done;
  sh[shstrtab_index].type = ELF_SHT_STRTAB;
  sh[shstrtab_index].addralign = 1;
  if (name_table_add(obj, &shstrtab, ".shstrtab",
                     &sh[shstrtab_index].name_off) != 0)
    goto done;

  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    const Section *sec = &obj->sections[s];
    for (i = 0; i < sec->reloc_count; i++) {
      if (sec->relocs[i].section_target)
        need_sec_sym[sec->relocs[i].target_section] = true;
    }
  }
  {
    uint64_t sec_sym_count = 0;
    for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
      if (need_sec_sym[s])
        sec_sym_count++;
    }
    if ((uint64_t)obj->symbol_count >
        (uint64_t)UINT32_MAX - 1 - sec_sym_count) {
      set_error(obj, "too many ELF symbols");
      goto done;
    }
    sym_count = 1 + (size_t)sec_sym_count + obj->symbol_count;
  }
  syms = qcc_calloc_array(sym_count, sizeof *syms);
  if (!syms) {
    set_error(obj, "out of memory");
    goto done;
  }
  if (obj->symbol_count > 0) {
    sym_map = qcc_malloc_array(obj->symbol_count, sizeof *sym_map);
    if (!sym_map) {
      set_error(obj, "out of memory");
      goto done;
    }
  }

  sym_index = 1;
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    if (!need_sec_sym[s])
      continue;
    sec_sym[s] = sym_index;
    syms[sym_index].name_off = 0;
    syms[sym_index].info = (uint8_t)((ELF_STB_LOCAL << 4) | ELF_STT_SECTION);
    syms[sym_index].shndx = (uint16_t)(s + 1);
    syms[sym_index].value = 0;
    syms[sym_index].size = 0;
    sym_index++;
  }
  for (i = 0; i < obj->symbol_count; i++) {
    const Symbol *sym = &obj->symbols[i];
    ElfSymOut *out;
    if (sym->binding != X86_SYMBOL_LOCAL || !sym->defined)
      continue;
    out = &syms[sym_index];
    if (name_table_add(obj, &strtab, sym->name, &out->name_off) != 0)
      goto done;
    out->info = elf_symbol_info(sym->binding, sym->kind);
    out->shndx = (uint16_t)((unsigned)sym->section + 1);
    out->value = sym->offset;
    out->size = sym->size;
    sym_map[i] = sym_index;
    sym_index++;
  }
  first_global = sym_index;
  for (i = 0; i < obj->symbol_count; i++) {
    const Symbol *sym = &obj->symbols[i];
    ElfSymOut *out;
    if (sym->binding != X86_SYMBOL_GLOBAL)
      continue;
    out = &syms[sym_index];
    if (name_table_add(obj, &strtab, sym->name, &out->name_off) != 0)
      goto done;
    if (sym->defined) {
      out->info = elf_symbol_info(sym->binding, sym->kind);
      out->shndx = (uint16_t)((unsigned)sym->section + 1);
      out->value = sym->offset;
      out->size = sym->size;
    } else {
      out->info = (uint8_t)(ELF_STB_GLOBAL << 4);
      if (sym->kind == X86_SYMBOL_TLS)
        out->info |= ELF_STT_TLS;
      out->shndx = 0;
      out->value = 0;
      out->size = 0;
    }
    sym_map[i] = sym_index;
    sym_index++;
  }

  sh[symtab_index].info = first_global;
  sh[symtab_index].size = (uint64_t)sym_count * ELF_SYM_SIZE;
  sh[strtab_index].size = (uint64_t)strtab.size;
  sh[shstrtab_index].size = (uint64_t)shstrtab.size;

  offset = ELF_EHDR_SIZE;
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    if (layout_align(obj, &offset, sh[s + 1].addralign) != 0)
      goto done;
    sh[s + 1].offset = offset;
    if (!section_is_nobits((X86Section)s)) {
      if (layout_advance(obj, &offset, sh[s + 1].size) != 0)
        goto done;
    }
  }
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    if (rela_index[s] == 0)
      continue;
    if (layout_align(obj, &offset, 8) != 0)
      goto done;
    sh[rela_index[s]].offset = offset;
    if (layout_advance(obj, &offset, sh[rela_index[s]].size) != 0)
      goto done;
  }
  if (layout_align(obj, &offset, 8) != 0)
    goto done;
  sh[symtab_index].offset = offset;
  if (layout_advance(obj, &offset, sh[symtab_index].size) != 0)
    goto done;
  sh[strtab_index].offset = offset;
  if (layout_advance(obj, &offset, sh[strtab_index].size) != 0)
    goto done;
  sh[shstrtab_index].offset = offset;
  if (layout_advance(obj, &offset, sh[shstrtab_index].size) != 0)
    goto done;
  if (layout_align(obj, &offset, 8) != 0)
    goto done;
  shoff = offset;
  if (layout_advance(obj, &offset, (uint64_t)sec_count * ELF_SHDR_SIZE) != 0)
    goto done;

  if (buf_zeros(obj, &file, (size_t)offset) != 0)
    goto done;

  memcpy(file.data, "\x7f" "ELF", 4);
  file.data[4] = 2;
  file.data[5] = 1;
  file.data[6] = 1;
  file.data[7] = 0;
  file.data[8] = 0;
  wr16(file.data + 16, ELF_ET_REL);
  wr16(file.data + 18, ELF_EM_X86_64);
  wr32(file.data + 20, 1);
  wr64(file.data + 24, 0);
  wr64(file.data + 32, 0);
  wr64(file.data + 40, shoff);
  wr32(file.data + 48, 0);
  wr16(file.data + 52, ELF_EHDR_SIZE);
  wr16(file.data + 54, 0);
  wr16(file.data + 56, 0);
  wr16(file.data + 58, ELF_SHDR_SIZE);
  wr16(file.data + 60, (uint16_t)sec_count);
  wr16(file.data + 62, (uint16_t)shstrtab_index);

  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    const Section *sec = &obj->sections[s];
    size_t base;
    if (section_is_nobits((X86Section)s))
      continue;
    base = (size_t)sh[s + 1].offset;
    if (sec->size != 0)
      memcpy(file.data + base, sec->data, (size_t)sec->size);
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      memset(file.data + base + (size_t)reloc->offset, 0,
             (size_t)reloc_width(reloc->kind));
    }
  }
  for (s = 0; s < (unsigned)X86_SECTION_COUNT; s++) {
    const Section *sec;
    uint8_t *out;
    if (rela_index[s] == 0)
      continue;
    sec = &obj->sections[s];
    out = file.data + (size_t)sh[rela_index[s]].offset;
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      uint32_t target;
      uint64_t info;
      if (reloc->section_target) {
        target = sec_sym[reloc->target_section];
      } else {
        target = sym_map[reloc->target_symbol];
      }
      if (target >= sym_count) {
        set_error(obj, "internal ELF relocation symbol index overflow");
        goto done;
      }
      info = ((uint64_t)target << 32) | elf_reloc_type(reloc->kind);
      wr64(out, reloc->offset);
      wr64(out + 8, info);
      wr64(out + 16, (uint64_t)reloc->addend);
      out += ELF_RELA_SIZE;
    }
  }
  {
    uint8_t *out = file.data + (size_t)sh[symtab_index].offset;
    for (i = 0; i < sym_count; i++) {
      wr32(out, syms[i].name_off);
      out[4] = syms[i].info;
      out[5] = 0;
      wr16(out + 6, syms[i].shndx);
      wr64(out + 8, syms[i].value);
      wr64(out + 16, syms[i].size);
      out += ELF_SYM_SIZE;
    }
  }
  if (strtab.size != 0)
    memcpy(file.data + (size_t)sh[strtab_index].offset, strtab.data,
           strtab.size);
  if (shstrtab.size != 0)
    memcpy(file.data + (size_t)sh[shstrtab_index].offset, shstrtab.data,
           shstrtab.size);

  {
    uint8_t *out = file.data + (size_t)shoff;
    for (s = 0; s < sec_count; s++) {
      wr32(out + 0, sh[s].name_off);
      wr32(out + 4, sh[s].type);
      wr64(out + 8, sh[s].flags);
      wr64(out + 16, 0);
      wr64(out + 24, sh[s].offset);
      wr64(out + 32, sh[s].size);
      wr32(out + 40, sh[s].link);
      wr32(out + 44, sh[s].info);
      wr64(out + 48, sh[s].addralign);
      wr64(out + 56, sh[s].entsize);
      out += ELF_SHDR_SIZE;
    }
  }

  rc = write_buffer(obj, path, file.data, file.size);

done:
  free(syms);
  free(sym_map);
  buf_free(&strtab);
  buf_free(&shstrtab);
  buf_free(&file);
  return rc;
}

typedef struct {
  uint8_t name[8];
  uint32_t value;
  int16_t section_number;
  uint16_t type;
  uint8_t storage_class;
  uint8_t aux_count;
} CoffSymOut;

static void coff_inline_name(uint8_t out[8], const char *name) {
  size_t len = strlen(name);
  memset(out, 0, 8);
  memcpy(out, name, len);
}

static int coff_name_set(X86Object *obj, ByteBuf *strtab, const char *name,
                         uint8_t out[8]) {
  size_t len = strlen(name);
  uint32_t offset;

  if (len <= 8) {
    coff_inline_name(out, name);
    return 0;
  }
  memset(out, 0, 4);
  if (name_table_add(obj, strtab, name, &offset) != 0)
    return -1;
  wr32(out + 4, offset);
  return 0;
}

static uint32_t coff_section_characteristics(X86Section section,
                                             const Section *sec) {
  uint32_t result = 0;
  uint32_t align_log = 0;
  uint64_t alignment = sec->align;

  while ((UINT64_C(1) << align_log) < alignment)
    align_log++;
  result |= (align_log + 1u) << 20;
  if (section == X86_SECTION_BSS)
    result |= COFF_SCN_CNT_UNINITIALIZED_DATA;
  else if (sec->flags & X86_SECTION_FLAG_CODE)
    result |= COFF_SCN_CNT_CODE;
  else
    result |= COFF_SCN_CNT_INITIALIZED_DATA;
  if (sec->flags & X86_SECTION_FLAG_EXEC)
    result |= COFF_SCN_MEM_EXECUTE;
  if (sec->flags & X86_SECTION_FLAG_ALLOC)
    result |= COFF_SCN_MEM_READ;
  if (sec->flags & X86_SECTION_FLAG_WRITE)
    result |= COFF_SCN_MEM_WRITE;
  return result;
}

static int coff_limit_u32(X86Object *obj, uint64_t value, const char *what) {
  if (value > UINT32_MAX) {
    set_error(obj, "COFF %s exceeds 32-bit limit", what);
    return -1;
  }
  return 0;
}

static int write_coff(X86Object *obj, const char *path) {
  static const char *const section_names[X86_SECTION_COUNT] = {
      ".text", ".rodata", ".data", ".bss"};
  uint32_t raw_ptr[4] = {0, 0, 0, 0};
  uint32_t raw_size[4] = {0, 0, 0, 0};
  uint32_t reloc_ptr[4] = {0, 0, 0, 0};
  uint16_t reloc_count[4] = {0, 0, 0, 0};
  uint32_t characteristics[4] = {0, 0, 0, 0};
  CoffSymOut *syms = NULL;
  uint32_t *slot_map = NULL;
  ByteBuf strtab = {0};
  ByteBuf file = {0};
  uint64_t offset;
  uint64_t strtab_offset;
  uint64_t symtab_offset;
  size_t sym_count;
  size_t slot;
  unsigned s;
  size_t i;
  int rc = -1;

  if (obj->symbol_count > (size_t)UINT32_MAX - COFF_SECTION_SLOTS) {
    set_error(obj, "too many COFF symbols");
    return -1;
  }
  sym_count = COFF_SECTION_SLOTS + obj->symbol_count;
  syms = qcc_calloc_array(sym_count, sizeof *syms);
  if (!syms) {
    set_error(obj, "out of memory");
    goto done;
  }
  if (obj->symbol_count > 0) {
    slot_map = qcc_malloc_array(obj->symbol_count, sizeof *slot_map);
    if (!slot_map) {
      set_error(obj, "out of memory");
      goto done;
    }
  }
  if (buf_zeros(obj, &strtab, 4) != 0)
    goto done;

  for (s = 0; s < 4; s++) {
    const Section *sec = &obj->sections[s];
    CoffSymOut *out = &syms[2 * s];
    if (sec->size > UINT32_MAX) {
      set_error(obj, "COFF section %s size exceeds 32-bit limit",
                section_names[s]);
      goto done;
    }
    if (sec->reloc_count > UINT16_MAX) {
      set_error(obj, "too many COFF relocations in one section");
      goto done;
    }
    coff_inline_name(out->name, section_names[s]);
    out->value = 0;
    out->section_number = (int16_t)(s + 1);
    out->type = 0;
    out->storage_class = COFF_SYM_CLASS_STATIC;
    out->aux_count = 1;
    raw_size[s] = (uint32_t)sec->size;
    reloc_count[s] = (uint16_t)sec->reloc_count;
    characteristics[s] = coff_section_characteristics((X86Section)s, sec);
  }

  slot = COFF_SECTION_SLOTS;
  for (i = 0; i < obj->symbol_count; i++) {
    const Symbol *sym = &obj->symbols[i];
    CoffSymOut *out;
    if (sym->binding != X86_SYMBOL_LOCAL || !sym->defined)
      continue;
    out = &syms[slot];
    if (coff_name_set(obj, &strtab, sym->name, out->name) != 0)
      goto done;
    out->value = (uint32_t)sym->offset;
    out->section_number = (int16_t)((unsigned)sym->section + 1);
    out->type = sym->kind == X86_SYMBOL_FUNCTION ? COFF_SYM_TYPE_FUNCTION : 0;
    out->storage_class = COFF_SYM_CLASS_STATIC;
    out->aux_count = 0;
    slot_map[i] = (uint32_t)slot;
    slot++;
  }
  for (i = 0; i < obj->symbol_count; i++) {
    const Symbol *sym = &obj->symbols[i];
    CoffSymOut *out;
    if (sym->binding != X86_SYMBOL_GLOBAL)
      continue;
    out = &syms[slot];
    if (coff_name_set(obj, &strtab, sym->name, out->name) != 0)
      goto done;
    if (sym->defined) {
      out->value = (uint32_t)sym->offset;
      out->section_number = (int16_t)((unsigned)sym->section + 1);
      out->type = sym->kind == X86_SYMBOL_FUNCTION ? COFF_SYM_TYPE_FUNCTION : 0;
    } else {
      out->value = 0;
      out->section_number = 0;
      out->type = 0;
    }
    out->storage_class = COFF_SYM_CLASS_EXTERNAL;
    out->aux_count = 0;
    slot_map[i] = (uint32_t)slot;
    slot++;
  }

  for (s = 0; s < 4; s++) {
    const Section *sec = &obj->sections[s];
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      if (reloc->offset > UINT32_MAX) {
        set_error(obj, "COFF relocation offset exceeds 32-bit limit");
        goto done;
      }
    }
  }
  strtab_offset = 0;
  symtab_offset = 0;

  offset = 20u + (uint64_t)COFF_SECTION_SYMBOLS * COFF_SECTION_HEADER_SIZE;
  for (s = 0; s < 4; s++) {
    const Section *sec = &obj->sections[s];
    uint64_t alignment;
    if (s == (unsigned)X86_SECTION_BSS)
      continue;
    alignment = sec->align > 4 ? sec->align : 4;
    if (layout_align(obj, &offset, alignment) != 0)
      goto done;
    if (coff_limit_u32(obj, offset, "file offset") != 0)
      goto done;
    raw_ptr[s] = (uint32_t)offset;
    if (layout_advance(obj, &offset, sec->size) != 0)
      goto done;
  }
  for (s = 0; s < 4; s++) {
    const Section *sec = &obj->sections[s];
    if (sec->reloc_count == 0)
      continue;
    if (layout_align(obj, &offset, 4) != 0)
      goto done;
    if (coff_limit_u32(obj, offset, "relocation offset") != 0)
      goto done;
    reloc_ptr[s] = (uint32_t)offset;
    if (layout_advance(obj, &offset,
                       (uint64_t)sec->reloc_count * COFF_RELOC_SIZE) != 0)
      goto done;
  }
  if (layout_align(obj, &offset, 4) != 0)
    goto done;
  if (coff_limit_u32(obj, offset, "symbol table offset") != 0)
    goto done;
  symtab_offset = offset;
  if (layout_advance(obj, &offset,
                     (uint64_t)sym_count * COFF_SYMBOL_SIZE) != 0)
    goto done;
  if (coff_limit_u32(obj, offset, "file size") != 0)
    goto done;
  strtab_offset = offset;
  if (layout_advance(obj, &offset, strtab.size) != 0)
    goto done;
  if (coff_limit_u32(obj, offset, "file size") != 0)
    goto done;

  if (buf_zeros(obj, &file, (size_t)offset) != 0)
    goto done;
  wr32(strtab.data, (uint32_t)strtab.size);

  wr16(file.data + 0, COFF_MACHINE_AMD64);
  wr16(file.data + 2, COFF_SECTION_SYMBOLS);
  wr32(file.data + 4, 0);
  wr32(file.data + 8, (uint32_t)symtab_offset);
  wr32(file.data + 12, (uint32_t)sym_count);
  wr16(file.data + 16, 0);
  wr16(file.data + 18, 0);

  for (s = 0; s < 4; s++) {
    uint8_t *out = file.data + 20u + (uint64_t)s * COFF_SECTION_HEADER_SIZE;
    coff_inline_name(out, section_names[s]);
    wr32(out + 8, 0);
    wr32(out + 12, 0);
    wr32(out + 16, raw_size[s]);
    wr32(out + 20, raw_ptr[s]);
    wr32(out + 24, reloc_ptr[s]);
    wr32(out + 28, 0);
    wr16(out + 32, reloc_count[s]);
    wr16(out + 34, 0);
    wr32(out + 36, characteristics[s]);
  }

  for (s = 0; s < 3; s++) {
    const Section *sec = &obj->sections[s];
    uint8_t *raw = file.data + raw_ptr[s];
    if (sec->size != 0)
      memcpy(raw, sec->data, (size_t)sec->size);
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      uint8_t *field = raw + (size_t)reloc->offset;
      if (reloc->kind == X86_RELOC_ABS64) {
        wr64(field, (uint64_t)reloc->addend);
      } else {
        int64_t field_value = reloc->addend + 4;
        wr32(field, (uint32_t)(uint64_t)field_value);
      }
    }
  }
  for (s = 0; s < 3; s++) {
    const Section *sec = &obj->sections[s];
    uint8_t *out;
    if (sec->reloc_count == 0)
      continue;
    out = file.data + reloc_ptr[s];
    for (i = 0; i < sec->reloc_count; i++) {
      const Reloc *reloc = &sec->relocs[i];
      uint32_t target = reloc->section_target
                            ? (uint32_t)(2u * (unsigned)reloc->target_section)
                            : slot_map[reloc->target_symbol];
      uint16_t type = reloc->kind == X86_RELOC_ABS64
                          ? COFF_REL_AMD64_ADDR64
                          : COFF_REL_AMD64_REL32;
      wr32(out + 0, (uint32_t)reloc->offset);
      wr32(out + 4, target);
      wr16(out + 8, type);
      out += COFF_RELOC_SIZE;
    }
  }
  {
    uint8_t *out = file.data + (size_t)symtab_offset;
    for (i = 0; i < sym_count; i++) {
      memcpy(out, syms[i].name, 8);
      wr32(out + 8, syms[i].value);
      wr16(out + 12, (uint16_t)syms[i].section_number);
      wr16(out + 14, syms[i].type);
      out[16] = syms[i].storage_class;
      out[17] = syms[i].aux_count;
      out += COFF_SYMBOL_SIZE;
    }
  }
  for (s = 0; s < 4; s++) {
    const Section *sec = &obj->sections[s];
    uint8_t *aux = file.data + (size_t)symtab_offset +
                   ((size_t)2 * s + 1) * COFF_SYMBOL_SIZE;
    memset(aux, 0, COFF_SYMBOL_SIZE);
    wr32(aux + 0, (uint32_t)sec->size);
    wr16(aux + 4, (uint16_t)sec->reloc_count);
    wr16(aux + 6, 0);
    wr32(aux + 8, 0);
    wr16(aux + 12, (uint16_t)(s + 1));
    aux[14] = 0;
  }
  memcpy(file.data + (size_t)strtab_offset, strtab.data, strtab.size);

  rc = write_buffer(obj, path, file.data, file.size);

done:
  free(syms);
  free(slot_map);
  buf_free(&strtab);
  buf_free(&file);
  return rc;
}

int x86_object_write(X86Object *obj, const char *path) {
  if (!obj)
    return -1;
  if (obj->error[0] != '\0')
    return -1;
  if (!path || path[0] == '\0') {
    set_error(obj, "output path is null or empty");
    return -1;
  }
  if (validate_object(obj) != 0)
    return -1;
  if (obj->format == X86_OBJECT_ELF64)
    return write_elf(obj, path);
  return write_coff(obj, path);
}
