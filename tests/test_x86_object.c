#include "qcc/x86_object.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                           \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
      exit(1);                                                                \
    }                                                                         \
  } while (0)

#define CHECK_ERROR_CONTAINS(obj, needle)                                     \
  do {                                                                        \
    const char *msg_ = x86_object_error(obj);                                 \
    if (!msg_ || strstr(msg_, needle) == NULL) {                              \
      fprintf(stderr, "FAIL %s:%d: error missing '%s' (got: %s)\n",           \
              __FILE__, __LINE__, needle, msg_ ? msg_ : "<none>");            \
      exit(1);                                                                \
    }                                                                         \
  } while (0)

#define ELF_LOCAL_FUNC "elf_local_helper_function_with_a_very_long_name_0123456789"
#define ELF_EXT_FUNC "external_function_referenced_by_elf_object_with_long_name"
#define ELF_EXT_DATA "external_data_object_referenced_absolutely_by_elf"
#define ELF_LOCAL_RO "elf_local_rodata_message_with_a_very_long_name_abcdef"
#define ELF_LOCAL_BSS "elf_local_bss_tail_with_a_very_long_name_ghijklmnop"
#define COFF_LOCAL_FUNC "coff_local_helper_function_with_a_very_long_name_0123456789"
#define COFF_EXT_FUNC "external_function_referenced_by_coff_object_with_long_name"
#define COFF_EXT_DATA "external_data_object_referenced_absolutely_by_coff"
#define COFF_LOCAL_RO "coff_local_rodata_message_with_a_very_long_name_abcdef"
#define COFF_LOCAL_BSS "coff_local_bss_tail_with_a_very_long_name_ghijklmnop"

static uint16_t rd16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p) {
  return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static uint8_t *read_file(const char *path, size_t *out_size) {
  FILE *file = fopen(path, "rb");
  long end;
  uint8_t *data;

  CHECK(file != NULL);
  CHECK(fseek(file, 0, SEEK_END) == 0);
  end = ftell(file);
  CHECK(end >= 0);
  CHECK(fseek(file, 0, SEEK_SET) == 0);
  data = malloc((size_t)end != 0 ? (size_t)end : 1);
  CHECK(data != NULL);
  if (end > 0)
    CHECK(fread(data, 1, (size_t)end, file) == (size_t)end);
  CHECK(fclose(file) == 0);
  *out_size = (size_t)end;
  return data;
}

static int file_exists(const char *path) {
  FILE *file = fopen(path, "rb");
  if (!file)
    return 0;
  fclose(file);
  return 1;
}

static void temp_path(char *out, size_t cap, const char *name) {
  const char *dir = getenv("TEMP");
  int written;
  if (!dir || !*dir)
    dir = getenv("TMP");
  if (!dir || !*dir)
    dir = getenv("TMPDIR");
  if (!dir || !*dir)
    dir = ".";
  written = snprintf(out, cap, "%s/qcc_x86_object_%s", dir, name);
  CHECK(written > 0 && (size_t)written < cap);
}

typedef struct {
  X86SymbolId ext_func;
  X86SymbolId ext_data;
  X86SymbolId entry;
  X86SymbolId local_func;
  X86SymbolId local_ro;
  X86SymbolId jump;
  X86SymbolId zero_block;
  X86SymbolId local_bss;
} TestIds;

static const uint8_t expected_text[20] = {
    0xE8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x05, 0x00, 0x00,
    0x00, 0x00, 0xC3, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90, 0xC3};

static const uint8_t expected_elf_rodata[28] = {
    'h',  'i',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xDE, 0xAD, 0xBE, 0xEF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static const uint8_t expected_elf_data[12] = {0};

static const uint8_t expected_coff_rodata[28] = {
    'h',  'i',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xDE, 0xAD, 0xBE, 0xEF,
    0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static const uint8_t expected_coff_data[12] = {
    0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
    0x15, 0x00, 0x00, 0x00};

static void add_common_sections(X86Object *obj) {
  static const uint8_t text_bytes[13] = {
      0xE8, 0xFF, 0xFF, 0xFF, 0xFF, 0x48, 0x8D,
      0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0xC3};
  static const uint8_t tail[4] = {0x90, 0x90, 0x90, 0xC3};
  static const uint8_t rodata_text[3] = {'h', 'i', 0x00};
  static const uint8_t rodata_const[4] = {0xDE, 0xAD, 0xBE, 0xEF};
  static const uint8_t rodata_placeholder[8] = {
      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  static const uint8_t data_placeholder[12] = {
      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_TEXT,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_EXEC |
                X86_SECTION_FLAG_CODE) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 16) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, text_bytes,
                                  sizeof text_bytes) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 16) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, tail,
                                  sizeof tail) == 0);

  CHECK(x86_object_section_set_flags(obj, X86_SECTION_RODATA,
                                     X86_SECTION_FLAG_ALLOC) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_RODATA, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_RODATA, rodata_text,
                                  sizeof rodata_text) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_RODATA, 16) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_RODATA, rodata_const,
                                  sizeof rodata_const) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_RODATA,
                                  rodata_placeholder,
                                  sizeof rodata_placeholder) == 0);

  CHECK(x86_object_section_align(obj, X86_SECTION_DATA, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_DATA, data_placeholder,
                                  sizeof data_placeholder) == 0);

  CHECK(x86_object_section_align(obj, X86_SECTION_BSS, 16) == 0);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS, 24) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_BSS, 32) == 0);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS, 8) == 0);
}

static void add_common_symbols(X86Object *obj, TestIds *ids, int coff) {
  CHECK(x86_object_add_undefined(obj, coff ? COFF_EXT_FUNC : ELF_EXT_FUNC,
                                 &ids->ext_func) == 0);
  CHECK(x86_object_add_undefined(obj, coff ? COFF_EXT_DATA : ELF_EXT_DATA,
                                 &ids->ext_data) == 0);
  CHECK(x86_object_add_symbol(obj, "entry", X86_SECTION_TEXT, 0, 13,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_GLOBAL,
                              &ids->entry) == 0);
  CHECK(x86_object_add_symbol(obj, coff ? COFF_LOCAL_FUNC : ELF_LOCAL_FUNC,
                              X86_SECTION_TEXT, 16, 4,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_LOCAL,
                              &ids->local_func) == 0);
  CHECK(x86_object_add_symbol(obj, coff ? COFF_LOCAL_RO : ELF_LOCAL_RO,
                              X86_SECTION_RODATA, 0, 3, X86_SYMBOL_DATA,
                              X86_SYMBOL_LOCAL, &ids->local_ro) == 0);
  CHECK(x86_object_add_symbol(obj, "jump", X86_SECTION_RODATA, 16, 4,
                              X86_SYMBOL_DATA, X86_SYMBOL_GLOBAL,
                              &ids->jump) == 0);
  CHECK(x86_object_add_symbol(obj, "zero_block", X86_SECTION_BSS, 0, 24,
                              X86_SYMBOL_DATA, X86_SYMBOL_GLOBAL,
                              &ids->zero_block) == 0);
  CHECK(x86_object_add_symbol(obj, coff ? COFF_LOCAL_BSS : ELF_LOCAL_BSS,
                              X86_SECTION_BSS, 32, 8, X86_SYMBOL_DATA,
                              X86_SYMBOL_LOCAL, &ids->local_bss) == 0);
}

static X86Object *build_elf(TestIds *ids) {
  X86Object *obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_error(obj) == NULL);
  add_common_sections(obj);
  add_common_symbols(obj, ids, 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 1, X86_RELOC_PLT32,
                             ids->ext_func, -4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 8, X86_RELOC_PC32,
                             ids->local_ro, -4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_RODATA, 20, X86_RELOC_ABS64,
                             ids->jump, 12) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_DATA, 0, X86_RELOC_ABS64,
                             ids->ext_data,
                             INT64_C(0x1122334455667788)) == 0);
  CHECK(x86_object_add_section_reloc(obj, X86_SECTION_DATA, 8,
                                     X86_RELOC_PC32, X86_SECTION_RODATA,
                                     17) == 0);
  return obj;
}

static X86Object *build_coff(TestIds *ids) {
  X86Object *obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(obj != NULL);
  add_common_sections(obj);
  add_common_symbols(obj, ids, 1);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 1, X86_RELOC_PC32,
                             ids->ext_func, -4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 8, X86_RELOC_PC32,
                             ids->local_ro, -4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_RODATA, 20, X86_RELOC_ABS64,
                             ids->jump, 12) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_DATA, 0, X86_RELOC_ABS64,
                             ids->ext_data,
                             INT64_C(0x1122334455667788)) == 0);
  CHECK(x86_object_add_section_reloc(obj, X86_SECTION_DATA, 8,
                                     X86_RELOC_PC32, X86_SECTION_RODATA,
                                     17) == 0);
  return obj;
}

typedef struct {
  uint32_t name;
  uint32_t type;
  uint64_t flags;
  uint64_t offset;
  uint64_t size;
  uint32_t link;
  uint32_t info;
  uint64_t addralign;
  uint64_t entsize;
} ElfShdr;

typedef struct {
  uint32_t name_off;
  uint8_t info;
  uint8_t other;
  uint16_t shndx;
  uint64_t value;
  uint64_t size;
} ElfSymRaw;

static const char *elf_sh_name(const uint8_t *file, size_t file_size,
                               const ElfShdr *sh, uint32_t count,
                               uint16_t shstrndx, uint32_t index) {
  const ElfShdr *str;
  uint64_t limit;
  uint32_t off;
  const char *name;

  CHECK(index < count);
  CHECK(shstrndx < count);
  str = &sh[shstrndx];
  CHECK(str->type == 3);
  CHECK(str->offset <= file_size && str->size <= file_size - str->offset);
  limit = str->size;
  off = sh[index].name;
  CHECK((uint64_t)off < limit);
  name = (const char *)(file + (size_t)str->offset + off);
  CHECK(memchr(name, 0, (size_t)(limit - off)) != NULL);
  return name;
}

static int elf_find_section(const uint8_t *file, size_t file_size,
                            const ElfShdr *sh, uint32_t count,
                            uint16_t shstrndx, const char *name) {
  uint32_t i;
  for (i = 1; i < count; i++) {
    if (strcmp(elf_sh_name(file, file_size, sh, count, shstrndx, i), name) ==
        0)
      return (int)i;
  }
  return -1;
}

static int elf_find_symbol(const ElfSymRaw *syms, size_t count,
                           const uint8_t *strtab, const char *name) {
  size_t i;
  for (i = 0; i < count; i++) {
    if (strcmp((const char *)(strtab + syms[i].name_off), name) == 0)
      return (int)i;
  }
  return -1;
}

static int check_elf_symbol(const ElfSymRaw *syms, size_t count,
                            const uint8_t *strtab, const char *name,
                            uint8_t binding, uint8_t type, uint16_t shndx,
                            uint64_t value, uint64_t size) {
  int index = elf_find_symbol(syms, count, strtab, name);
  CHECK(index >= 0);
  CHECK((syms[index].info >> 4) == binding);
  CHECK((syms[index].info & 0x0fu) == type);
  CHECK(syms[index].other == 0);
  CHECK(syms[index].shndx == shndx);
  CHECK(syms[index].value == value);
  CHECK(syms[index].size == size);
  return index;
}

static void read_elf_rela(const uint8_t *rela, size_t index, uint64_t *offset,
                          uint32_t *symbol, uint32_t *type, int64_t *addend) {
  const uint8_t *p = rela + index * 24;
  uint64_t info = rd64(p + 8);
  *offset = rd64(p);
  *symbol = (uint32_t)(info >> 32);
  *type = (uint32_t)(info & 0xffffffffu);
  *addend = (int64_t)rd64(p + 16);
}

static void verify_elf(const uint8_t *buf, size_t size) {
  uint16_t shnum;
  uint16_t shstrndx;
  uint64_t shoff;
  ElfShdr sh[32];
  uint32_t i;
  int itext;
  int irodata;
  int idata;
  int ibss;
  int irtext;
  int irrodata;
  int irdata;
  int isym;
  int istr;
  int ishstr;
  int first_global;
  size_t nsyms;
  ElfSymRaw syms[32];
  const uint8_t *strtab;
  uint64_t strsize;
  int sec_sym;
  int ext_func;
  int ext_data;
  int local_ro;
  int jump;
  uint64_t off;
  uint32_t sym_index;
  uint32_t type;
  int64_t addend;

  CHECK(size >= 64);
  CHECK(memcmp(buf, "\x7f" "ELF", 4) == 0);
  CHECK(buf[4] == 2 && buf[5] == 1 && buf[6] == 1);
  CHECK(buf[7] == 0 && buf[8] == 0);
  CHECK(rd16(buf + 16) == 1);
  CHECK(rd16(buf + 18) == 62);
  CHECK(rd32(buf + 20) == 1);
  CHECK(rd64(buf + 24) == 0);
  CHECK(rd64(buf + 32) == 0);
  CHECK(rd32(buf + 48) == 0);
  CHECK(rd16(buf + 52) == 64);
  CHECK(rd16(buf + 54) == 0 && rd16(buf + 56) == 0);
  CHECK(rd16(buf + 58) == 64);
  shnum = rd16(buf + 60);
  shstrndx = rd16(buf + 62);
  shoff = rd64(buf + 40);
  CHECK(shnum == 13);
  CHECK(shstrndx < shnum);
  CHECK(shoff % 8 == 0);
  CHECK(shoff <= size && (uint64_t)shnum * 64 <= size - (size_t)shoff);
  for (i = 0; i < shnum; i++) {
    const uint8_t *p = buf + (size_t)shoff + (size_t)i * 64;
    sh[i].name = rd32(p);
    sh[i].type = rd32(p + 4);
    sh[i].flags = rd64(p + 8);
    sh[i].offset = rd64(p + 24);
    sh[i].size = rd64(p + 32);
    sh[i].link = rd32(p + 40);
    sh[i].info = rd32(p + 44);
    sh[i].addralign = rd64(p + 48);
    sh[i].entsize = rd64(p + 56);
  }
  CHECK(sh[0].name == 0 && sh[0].type == 0 && sh[0].offset == 0 &&
        sh[0].size == 0);
  CHECK(strcmp(elf_sh_name(buf, size, sh, shnum, shstrndx, shstrndx),
               ".shstrtab") == 0);
  itext = elf_find_section(buf, size, sh, shnum, shstrndx, ".text");
  irodata = elf_find_section(buf, size, sh, shnum, shstrndx, ".rodata");
  idata = elf_find_section(buf, size, sh, shnum, shstrndx, ".data");
  ibss = elf_find_section(buf, size, sh, shnum, shstrndx, ".bss");
  irtext = elf_find_section(buf, size, sh, shnum, shstrndx, ".rela.text");
  irrodata =
      elf_find_section(buf, size, sh, shnum, shstrndx, ".rela.rodata");
  irdata = elf_find_section(buf, size, sh, shnum, shstrndx, ".rela.data");
  isym = elf_find_section(buf, size, sh, shnum, shstrndx, ".symtab");
  istr = elf_find_section(buf, size, sh, shnum, shstrndx, ".strtab");
  ishstr = elf_find_section(buf, size, sh, shnum, shstrndx, ".shstrtab");
  CHECK(itext > 0 && irodata > 0 && idata > 0 && ibss > 0);
  CHECK(irtext > 0 && irrodata > 0 && irdata > 0);
  CHECK(isym > 0 && istr > 0 && ishstr == (int)shstrndx);

  for (i = 1; i < shnum; i++) {
    if ((int)i == ibss)
      CHECK(sh[i].offset <= size);
    else
      CHECK(sh[i].offset <= size && sh[i].size <= size - sh[i].offset);
  }

  CHECK(sh[itext].type == 1 && sh[itext].flags == 6);
  CHECK(sh[itext].addralign == 16 && sh[itext].entsize == 0);
  CHECK(sh[itext].offset % 16 == 0 && sh[itext].size == 20);
  CHECK(memcmp(buf + (size_t)sh[itext].offset, expected_text, 20) == 0);

  CHECK(sh[irodata].type == 1 && sh[irodata].flags == 2);
  CHECK(sh[irodata].addralign == 16 && sh[irodata].entsize == 0);
  CHECK(sh[irodata].offset % 16 == 0 && sh[irodata].size == 28);
  CHECK(memcmp(buf + (size_t)sh[irodata].offset, expected_elf_rodata, 28) ==
        0);

  CHECK(sh[idata].type == 1 && sh[idata].flags == 3);
  CHECK(sh[idata].addralign == 8 && sh[idata].entsize == 0);
  CHECK(sh[idata].offset % 8 == 0 && sh[idata].size == 12);
  CHECK(memcmp(buf + (size_t)sh[idata].offset, expected_elf_data, 12) == 0);

  CHECK(sh[ibss].type == 8 && sh[ibss].flags == 3);
  CHECK(sh[ibss].addralign == 32 && sh[ibss].entsize == 0);
  CHECK(sh[ibss].offset % 32 == 0 && sh[ibss].size == 40);

  CHECK(sh[irtext].type == 4 && sh[irtext].flags == 0x40);
  CHECK(sh[irtext].addralign == 8 && sh[irtext].entsize == 24);
  CHECK(sh[irtext].offset % 8 == 0 && sh[irtext].size == 48);
  CHECK(sh[irtext].link == (uint32_t)isym && sh[irtext].info == (uint32_t)itext);
  CHECK(sh[irrodata].type == 4 && sh[irrodata].flags == 0x40);
  CHECK(sh[irrodata].addralign == 8 && sh[irrodata].entsize == 24);
  CHECK(sh[irrodata].offset % 8 == 0 && sh[irrodata].size == 24);
  CHECK(sh[irrodata].link == (uint32_t)isym &&
        sh[irrodata].info == (uint32_t)irodata);
  CHECK(sh[irdata].type == 4 && sh[irdata].flags == 0x40);
  CHECK(sh[irdata].addralign == 8 && sh[irdata].entsize == 24);
  CHECK(sh[irdata].offset % 8 == 0 && sh[irdata].size == 48);
  CHECK(sh[irdata].link == (uint32_t)isym &&
        sh[irdata].info == (uint32_t)idata);

  CHECK(sh[isym].type == 2 && sh[isym].flags == 0);
  CHECK(sh[isym].addralign == 8 && sh[isym].entsize == 24);
  CHECK(sh[isym].offset % 8 == 0);
  CHECK(sh[isym].link == (uint32_t)istr);
  CHECK(sh[isym].size == 240);
  CHECK(sh[istr].type == 3 && sh[istr].addralign == 1);
  CHECK(sh[ishstr].type == 3 && sh[ishstr].addralign == 1);

  strtab = buf + (size_t)sh[istr].offset;
  strsize = sh[istr].size;
  CHECK(strsize >= 1 && strtab[0] == 0);
  CHECK(strsize <= UINT32_MAX);
  nsyms = (size_t)(sh[isym].size / 24);
  CHECK(nsyms == 10 && nsyms <= 32);
  for (i = 0; i < (uint32_t)nsyms; i++) {
    const uint8_t *p = buf + (size_t)sh[isym].offset + (size_t)i * 24;
    const char *name;
    syms[i].name_off = rd32(p);
    syms[i].info = p[4];
    syms[i].other = p[5];
    syms[i].shndx = rd16(p + 6);
    syms[i].value = rd64(p + 8);
    syms[i].size = rd64(p + 16);
    CHECK((uint64_t)syms[i].name_off < strsize);
    name = (const char *)(strtab + syms[i].name_off);
    CHECK(memchr(name, 0, (size_t)(strsize - syms[i].name_off)) != NULL);
  }
  CHECK(syms[0].name_off == 0 && syms[0].info == 0 && syms[0].shndx == 0 &&
        syms[0].value == 0 && syms[0].size == 0);
  first_global = (int)sh[isym].info;
  CHECK(first_global == 5);
  for (i = 0; i < (uint32_t)nsyms; i++) {
    uint8_t binding = (uint8_t)(syms[i].info >> 4);
    if ((int)i < first_global)
      CHECK(binding == 0);
    else
      CHECK(binding == 1);
  }
  sec_sym = -1;
  for (i = 0; i < (uint32_t)first_global; i++) {
    if (syms[i].info == 3 && syms[i].shndx == (uint16_t)irodata &&
        syms[i].name_off == 0) {
      CHECK(sec_sym < 0);
      sec_sym = (int)i;
    }
  }
  CHECK(sec_sym > 0);

  ext_func = check_elf_symbol(syms, nsyms, strtab, ELF_EXT_FUNC, 1, 0, 0, 0,
                              0);
  ext_data = check_elf_symbol(syms, nsyms, strtab, ELF_EXT_DATA, 1, 0, 0, 0,
                              0);
  CHECK(check_elf_symbol(syms, nsyms, strtab, "entry", 1, 2,
                         (uint16_t)itext, 0, 13) >= 0);
  CHECK(check_elf_symbol(syms, nsyms, strtab, ELF_LOCAL_FUNC, 0, 2,
                         (uint16_t)itext, 16, 4) >= 0);
  local_ro = check_elf_symbol(syms, nsyms, strtab, ELF_LOCAL_RO, 0, 1,
                              (uint16_t)irodata, 0, 3);
  jump = check_elf_symbol(syms, nsyms, strtab, "jump", 1, 1,
                          (uint16_t)irodata, 16, 4);
  CHECK(check_elf_symbol(syms, nsyms, strtab, "zero_block", 1, 1,
                         (uint16_t)ibss, 0, 24) >= 0);
  CHECK(check_elf_symbol(syms, nsyms, strtab, ELF_LOCAL_BSS, 0, 1,
                         (uint16_t)ibss, 32, 8) >= 0);

  read_elf_rela(buf + (size_t)sh[irtext].offset, 0, &off, &sym_index, &type,
                &addend);
  CHECK(off == 1 && type == 4 && (int)sym_index == ext_func && addend == -4);
  read_elf_rela(buf + (size_t)sh[irtext].offset, 1, &off, &sym_index, &type,
                &addend);
  CHECK(off == 8 && type == 2 && (int)sym_index == local_ro && addend == -4);
  read_elf_rela(buf + (size_t)sh[irrodata].offset, 0, &off, &sym_index, &type,
                &addend);
  CHECK(off == 20 && type == 1 && (int)sym_index == jump && addend == 12);
  read_elf_rela(buf + (size_t)sh[irdata].offset, 0, &off, &sym_index, &type,
                &addend);
  CHECK(off == 0 && type == 1 && (int)sym_index == ext_data &&
        addend == INT64_C(0x1122334455667788));
  read_elf_rela(buf + (size_t)sh[irdata].offset, 1, &off, &sym_index, &type,
                &addend);
  CHECK(off == 8 && type == 2 && (int)sym_index == sec_sym && addend == 17);
}

typedef struct {
  char name[128];
  uint32_t value;
  int16_t section;
  uint16_t type;
  uint8_t storage;
  uint8_t aux;
} CoffSymView;

typedef struct {
  uint32_t raw_size;
  uint32_t raw_ptr;
  uint32_t rel_ptr;
  uint32_t characteristics;
  uint16_t rel_count;
} CoffSec;

static void check_coff_name8(const uint8_t *p, const char *name) {
  uint8_t expected[8] = {0};
  size_t len = strlen(name);
  CHECK(len <= 8);
  memcpy(expected, name, len);
  CHECK(memcmp(p, expected, 8) == 0);
}

static void coff_decode_name(const uint8_t *file, size_t size,
                             const uint8_t *rec, size_t stroff,
                             uint32_t strsize, char *out, size_t out_cap) {
  if (rd32(rec) == 0) {
    uint32_t off = rd32(rec + 4);
    const char *name;
    size_t avail;
    CHECK(off >= 4 && off < strsize);
    CHECK(stroff <= size && size - stroff >= (size_t)strsize);
    avail = (size_t)(strsize - off);
    name = (const char *)(file + stroff + off);
    CHECK(memchr(name, 0, avail) != NULL);
    CHECK(strlen(name) + 1 <= out_cap);
    memcpy(out, name, strlen(name) + 1);
  } else {
    size_t len = 0;
    while (len < 8 && rec[len] != 0)
      len++;
    CHECK(len < out_cap);
    memcpy(out, rec, len);
    out[len] = '\0';
  }
}

static int coff_find_symbol(const CoffSymView *syms, size_t count,
                            const char *name) {
  size_t i;
  for (i = 0; i < count; i++) {
    if (strcmp(syms[i].name, name) == 0)
      return (int)i;
  }
  return -1;
}

static int check_coff_symbol(const CoffSymView *syms, size_t count,
                             const char *name, uint32_t value,
                             int16_t section, uint16_t type,
                             uint8_t storage) {
  int index = coff_find_symbol(syms, count, name);
  CHECK(index >= 0);
  CHECK(syms[index].value == value);
  CHECK(syms[index].section == section);
  CHECK(syms[index].type == type);
  CHECK(syms[index].storage == storage);
  CHECK(syms[index].aux == 0);
  return index;
}

static void check_coff_inline_name(const uint8_t *file, uint32_t symptr,
                                   int slot, const char *name) {
  uint8_t expected[8] = {0};
  size_t len = strlen(name);
  CHECK(len <= 8);
  memcpy(expected, name, len);
  CHECK(memcmp(file + (size_t)symptr + (size_t)slot * 18, expected, 8) == 0);
}

static void check_coff_long_name(const uint8_t *file, size_t size,
                                 uint32_t symptr, int slot, size_t stroff,
                                 uint32_t strsize, const char *name) {
  const uint8_t *rec = file + (size_t)symptr + (size_t)slot * 18;
  uint32_t off;
  CHECK(rd32(rec) == 0);
  off = rd32(rec + 4);
  CHECK(off >= 4 && off < strsize);
  CHECK(stroff <= size && size - stroff >= (size_t)strsize);
  CHECK(strsize - off > strlen(name));
  CHECK(strcmp((const char *)(file + stroff + off), name) == 0);
}

typedef struct {
  uint32_t offset;
  uint32_t symbol;
  uint16_t type;
} CoffRel;

static CoffRel read_coff_rel(const uint8_t *table, size_t index) {
  const uint8_t *p = table + index * 10;
  CoffRel rel;
  rel.offset = rd32(p);
  rel.symbol = rd32(p + 4);
  rel.type = rd16(p + 8);
  return rel;
}

static void verify_coff(const uint8_t *buf, size_t size) {
  static const char *const sec_names[4] = {
      ".text", ".rodata", ".data", ".bss"};
  static const char *const coff_sym_names[4] = {
      ".text", ".rodata", ".data", ".bss"};
  static const uint32_t alignments[4] = {16, 16, 8, 32};
  static const uint32_t raw_sizes[4] = {20, 28, 12, 40};
  static const uint16_t rel_counts[4] = {2, 1, 2, 0};
  static const uint32_t chars[4] = {0x60500020u, 0x40500040u, 0xC0400040u,
                                    0xC0600080u};
  CoffSec sec[4];
  uint32_t symptr;
  uint32_t nsym;
  size_t stroff;
  uint32_t strsize;
  CoffSymView syms[16];
  int local_func;
  int local_ro;
  int local_bss;
  int ext_func;
  int ext_data;
  int entry;
  int jump;
  int zero_block;
  uint32_t s;
  size_t i;
  CoffRel rel;

  CHECK(size >= 20 + 4 * 40);
  CHECK(rd16(buf + 0) == 0x8664);
  CHECK(rd16(buf + 2) == 4);
  CHECK(rd32(buf + 4) == 0);
  symptr = rd32(buf + 8);
  nsym = rd32(buf + 12);
  CHECK(rd16(buf + 16) == 0);
  CHECK(rd16(buf + 18) == 0);
  CHECK(nsym == 16);
  CHECK(symptr % 4 == 0);
  CHECK(symptr <= size && (size_t)nsym * 18 <= size - symptr);

  for (s = 0; s < 4; s++) {
    const uint8_t *p = buf + 20 + (size_t)s * 40;
    uint64_t needed_align;
    check_coff_name8(p, sec_names[s]);
    CHECK(rd32(p + 8) == 0 && rd32(p + 12) == 0);
    sec[s].raw_size = rd32(p + 16);
    sec[s].raw_ptr = rd32(p + 20);
    sec[s].rel_ptr = rd32(p + 24);
    sec[s].rel_count = rd16(p + 32);
    sec[s].characteristics = rd32(p + 36);
    CHECK(rd32(p + 28) == 0 && rd16(p + 34) == 0);
    CHECK(sec[s].raw_size == raw_sizes[s]);
    CHECK(sec[s].rel_count == rel_counts[s]);
    CHECK(sec[s].characteristics == chars[s]);
    if (s == (unsigned)X86_SECTION_BSS) {
      CHECK(sec[s].raw_ptr == 0 && sec[s].rel_ptr == 0);
    } else {
      needed_align = alignments[s] > 4 ? alignments[s] : 4;
      CHECK(sec[s].raw_ptr % needed_align == 0);
      CHECK((uint64_t)sec[s].raw_ptr + sec[s].raw_size <= size);
      if (sec[s].rel_count != 0) {
        CHECK(sec[s].rel_ptr % 4 == 0);
        CHECK(sec[s].rel_ptr <= size);
        CHECK((size_t)sec[s].rel_count * 10 <= size - sec[s].rel_ptr);
      }
    }
  }
  CHECK(memcmp(buf + sec[0].raw_ptr, expected_text, 20) == 0);
  CHECK(memcmp(buf + sec[1].raw_ptr, expected_coff_rodata, 28) == 0);
  CHECK(memcmp(buf + sec[2].raw_ptr, expected_coff_data, 12) == 0);

  CHECK((uint64_t)symptr + (uint64_t)nsym * 18 <= size);
  stroff = (size_t)symptr + (size_t)nsym * 18;
  CHECK(size - stroff >= 4);
  strsize = rd32(buf + stroff);
  CHECK(strsize >= 4 && (size_t)strsize == size - stroff);

  for (i = 0; i < (size_t)nsym; i++) {
    const uint8_t *rec = buf + symptr + i * 18;
    memset(&syms[i], 0, sizeof syms[i]);
    if (i == 1 || i == 3 || i == 5 || i == 7)
      continue;
    coff_decode_name(buf, size, rec, stroff, strsize, syms[i].name,
                     sizeof syms[i].name);
    syms[i].value = rd32(rec + 8);
    syms[i].section = (int16_t)rd16(rec + 12);
    syms[i].type = rd16(rec + 14);
    syms[i].storage = rec[16];
    syms[i].aux = rec[17];
  }
  for (s = 0; s < 4; s++) {
    const uint8_t *aux = buf + symptr + ((size_t)2 * s + 1) * 18;
    CHECK(strcmp(syms[2 * s].name, coff_sym_names[s]) == 0);
    CHECK(syms[2 * s].value == 0);
    CHECK(syms[2 * s].section == (int16_t)(s + 1));
    CHECK(syms[2 * s].type == 0);
    CHECK(syms[2 * s].storage == 3);
    CHECK(syms[2 * s].aux == 1);
    CHECK(rd32(aux + 0) == sec[s].raw_size);
    CHECK(rd16(aux + 4) == sec[s].rel_count);
    CHECK(rd16(aux + 6) == 0);
    CHECK(rd32(aux + 8) == 0);
    CHECK(rd16(aux + 12) == (uint16_t)(s + 1));
    CHECK(aux[14] == 0 && aux[15] == 0 && aux[16] == 0 && aux[17] == 0);
  }
  for (i = 8; i <= 10; i++) {
    CHECK(syms[i].storage == 3 && syms[i].aux == 0);
  }
  for (i = 11; i < 16; i++) {
    CHECK(syms[i].storage == 2 && syms[i].aux == 0);
  }

  local_func = check_coff_symbol(syms, 16, COFF_LOCAL_FUNC, 16, 1, 0x20, 3);
  local_ro = check_coff_symbol(syms, 16, COFF_LOCAL_RO, 0, 2, 0, 3);
  local_bss = check_coff_symbol(syms, 16, COFF_LOCAL_BSS, 32, 4, 0, 3);
  ext_func = check_coff_symbol(syms, 16, COFF_EXT_FUNC, 0, 0, 0, 2);
  ext_data = check_coff_symbol(syms, 16, COFF_EXT_DATA, 0, 0, 0, 2);
  entry = check_coff_symbol(syms, 16, "entry", 0, 1, 0x20, 2);
  jump = check_coff_symbol(syms, 16, "jump", 16, 2, 0, 2);
  zero_block = check_coff_symbol(syms, 16, "zero_block", 0, 4, 0, 2);

  CHECK(local_func >= 8 && local_ro >= 8 && local_bss >= 8);
  CHECK(ext_func >= 8 && ext_data >= 8 && entry >= 8);
  CHECK(jump >= 8 && zero_block >= 8);
  check_coff_inline_name(buf, symptr, entry, "entry");
  check_coff_inline_name(buf, symptr, jump, "jump");
  check_coff_long_name(buf, size, symptr, local_func, stroff, strsize,
                       COFF_LOCAL_FUNC);
  check_coff_long_name(buf, size, symptr, local_ro, stroff, strsize,
                       COFF_LOCAL_RO);
  check_coff_long_name(buf, size, symptr, local_bss, stroff, strsize,
                       COFF_LOCAL_BSS);
  check_coff_long_name(buf, size, symptr, ext_func, stroff, strsize,
                       COFF_EXT_FUNC);
  check_coff_long_name(buf, size, symptr, ext_data, stroff, strsize,
                       COFF_EXT_DATA);
  check_coff_long_name(buf, size, symptr, zero_block, stroff, strsize,
                       "zero_block");

  rel = read_coff_rel(buf + sec[0].rel_ptr, 0);
  CHECK(rel.offset == 1 && rel.type == 4 && rel.symbol == (uint32_t)ext_func);
  rel = read_coff_rel(buf + sec[0].rel_ptr, 1);
  CHECK(rel.offset == 8 && rel.type == 4 && rel.symbol == (uint32_t)local_ro);
  rel = read_coff_rel(buf + sec[1].rel_ptr, 0);
  CHECK(rel.offset == 20 && rel.type == 1 && rel.symbol == (uint32_t)jump);
  rel = read_coff_rel(buf + sec[2].rel_ptr, 0);
  CHECK(rel.offset == 0 && rel.type == 1 && rel.symbol == (uint32_t)ext_data);
  rel = read_coff_rel(buf + sec[2].rel_ptr, 1);
  CHECK(rel.offset == 8 && rel.type == 4 && rel.symbol == 2);
  CHECK(strcmp(syms[2].name, ".rodata") == 0);
  CHECK(strcmp(syms[rel.symbol].name, ".rodata") == 0);
}

static void test_elf(void) {
  TestIds ids1;
  TestIds ids2;
  X86Object *a = build_elf(&ids1);
  X86Object *b = build_elf(&ids2);
  char path1[512];
  char path2[512];
  size_t size1;
  size_t size2;
  size_t again_size;
  uint8_t *data1;
  uint8_t *data2;
  uint8_t *again;

  temp_path(path1, sizeof path1, "elf_a.o");
  temp_path(path2, sizeof path2, "elf_b.o");
  remove(path1);
  remove(path2);
  CHECK(x86_object_write(a, path1) == 0);
  CHECK(x86_object_error(a) == NULL);
  CHECK(x86_object_write(b, path2) == 0);
  data1 = read_file(path1, &size1);
  data2 = read_file(path2, &size2);
  CHECK(size1 == size2 && memcmp(data1, data2, size1) == 0);
  verify_elf(data1, size1);

  remove(path2);
  CHECK(x86_object_write(a, path2) == 0);
  again = read_file(path2, &again_size);
  CHECK(again_size == size1 && memcmp(again, data1, size1) == 0);

  free(again);
  free(data2);
  free(data1);
  x86_object_free(a);
  x86_object_free(b);
  remove(path1);
  remove(path2);
}

static void test_coff(void) {
  TestIds ids1;
  TestIds ids2;
  X86Object *a = build_coff(&ids1);
  X86Object *b = build_coff(&ids2);
  char path1[512];
  char path2[512];
  size_t size1;
  size_t size2;
  size_t again_size;
  uint8_t *data1;
  uint8_t *data2;
  uint8_t *again;

  temp_path(path1, sizeof path1, "coff_a.obj");
  temp_path(path2, sizeof path2, "coff_b.obj");
  remove(path1);
  remove(path2);
  CHECK(x86_object_write(a, path1) == 0);
  CHECK(x86_object_error(a) == NULL);
  CHECK(x86_object_write(b, path2) == 0);
  data1 = read_file(path1, &size1);
  data2 = read_file(path2, &size2);
  CHECK(size1 == size2 && memcmp(data1, data2, size1) == 0);
  verify_coff(data1, size1);

  remove(path2);
  CHECK(x86_object_write(a, path2) == 0);
  again = read_file(path2, &again_size);
  CHECK(again_size == size1 && memcmp(again, data1, size1) == 0);

  free(again);
  free(data2);
  free(data1);
  x86_object_free(a);
  x86_object_free(b);
  remove(path1);
  remove(path2);
}

static void test_custom_flags(void) {
  char path[512];
  size_t size;
  uint8_t *data;
  X86Object *obj;

  temp_path(path, sizeof path, "flags.o");
  remove(path);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_align(obj, X86_SECTION_RODATA, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_RODATA, "abcd", 4) == 0);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_RODATA,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE) == 0);
  CHECK(x86_object_write(obj, path) == 0);
  data = read_file(path, &size);
  {
    uint16_t shnum = rd16(data + 60);
    uint16_t shstrndx = rd16(data + 62);
    uint64_t shoff = rd64(data + 40);
    ElfShdr sh[16];
    uint32_t i;
    int idx;
    CHECK(shnum == 10 && shnum <= 16);
    CHECK(shoff <= size && (uint64_t)shnum * 64 <= size - (size_t)shoff);
    for (i = 0; i < shnum; i++) {
      const uint8_t *p = data + (size_t)shoff + (size_t)i * 64;
      sh[i].name = rd32(p);
      sh[i].type = rd32(p + 4);
      sh[i].flags = rd64(p + 8);
      sh[i].offset = rd64(p + 24);
      sh[i].size = rd64(p + 32);
      sh[i].link = rd32(p + 40);
      sh[i].info = rd32(p + 44);
      sh[i].addralign = rd64(p + 48);
      sh[i].entsize = rd64(p + 56);
    }
    idx = elf_find_section(data, size, sh, shnum, shstrndx, ".rodata");
    CHECK(idx > 0);
    CHECK(sh[idx].flags == 3 && sh[idx].addralign == 8 &&
          sh[idx].size == 4);
    CHECK(sh[idx].offset <= size && sh[idx].size <= size - sh[idx].offset);
    CHECK(memcmp(data + (size_t)sh[idx].offset, "abcd", 4) == 0);
  }
  free(data);
  x86_object_free(obj);
  remove(path);

  temp_path(path, sizeof path, "flags.obj");
  remove(path);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_align(obj, X86_SECTION_RODATA, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_RODATA, "abcd", 4) == 0);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_RODATA,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE) == 0);
  CHECK(x86_object_write(obj, path) == 0);
  data = read_file(path, &size);
  {
    const uint8_t *p = data + 20 + 40;
    check_coff_name8(p, ".rodata");
    CHECK(rd32(p + 16) == 4);
    CHECK(rd32(p + 36) == 0xC0400040u);
    CHECK(rd32(p + 20) % 8 == 0);
    CHECK((uint64_t)rd32(p + 20) + 4 <= size);
    CHECK(memcmp(data + rd32(p + 20), "abcd", 4) == 0);
  }
  free(data);
  x86_object_free(obj);
  remove(path);
}

static void test_elf_tls(void) {
  char path[512];
  static const uint8_t tdata_bytes[16] = {7, 0, 0, 0, 1, 0, 0, 0,
                                          0, 0, 0, 0, 0, 0, 0, 0};
  static const uint8_t text_bytes[16] = {0};
  static const uint8_t data_bytes[8] = {0};
  X86Object *obj;
  X86SymbolId tls_global, tls_local, tls_zero, ext_tls, data_sym;
  uint8_t *buf;
  size_t size;
  uint16_t shnum, shstrndx;
  uint64_t shoff;
  ElfShdr sh[32];
  ElfSymRaw syms[32];
  const uint8_t *strtab;
  size_t nsyms;
  int itext, idata, itdata, itbss, irtext, irtdata, isym, istr, ishstr;
  int tls_global_sym, tls_local_sym, tls_zero_sym, ext_tls_sym, data_sym_idx;
  uint64_t off;
  uint32_t sym_index, type;
  int64_t addend;
  uint32_t i;

  temp_path(path, sizeof path, "tls.o");
  remove(path);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_TDATA,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE |
                X86_SECTION_FLAG_TLS) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_TDATA, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TDATA, tdata_bytes,
                                  sizeof tdata_bytes) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_TBSS, 16) == 0);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TBSS, 8) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, text_bytes,
                                  sizeof text_bytes) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_DATA, data_bytes,
                                  sizeof data_bytes) == 0);
  CHECK(x86_object_add_symbol(obj, "tls_global", X86_SECTION_TDATA, 0, 4,
                              X86_SYMBOL_TLS, X86_SYMBOL_GLOBAL,
                              &tls_global) == 0);
  CHECK(x86_object_add_symbol(obj, "tls_local", X86_SECTION_TDATA, 4, 4,
                              X86_SYMBOL_TLS, X86_SYMBOL_LOCAL,
                              &tls_local) == 0);
  CHECK(x86_object_add_symbol(obj, "tls_zero", X86_SECTION_TBSS, 0, 8,
                              X86_SYMBOL_TLS, X86_SYMBOL_GLOBAL,
                              &tls_zero) == 0);
  CHECK(x86_object_add_undefined_tls(obj, "ext_tls", &ext_tls) == 0);
  CHECK(x86_object_add_symbol(obj, "data_sym", X86_SECTION_DATA, 0, 8,
                              X86_SYMBOL_DATA, X86_SYMBOL_GLOBAL,
                              &data_sym) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_TPOFF32,
                             tls_global, 0) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 4, X86_RELOC_TPOFF32,
                             tls_local, 0) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 8, X86_RELOC_TPOFF32,
                             tls_zero, 0) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 12, X86_RELOC_TPOFF32,
                             ext_tls, 0) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TDATA, 8, X86_RELOC_ABS64,
                             data_sym, 4) == 0);
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);

  buf = read_file(path, &size);
  CHECK(size >= 64);
  shnum = rd16(buf + 60);
  shstrndx = rd16(buf + 62);
  shoff = rd64(buf + 40);
  CHECK(shnum == 12 && shnum <= 32);
  CHECK(shoff <= size && (uint64_t)shnum * 64 <= size - (size_t)shoff);
  for (i = 0; i < shnum; i++) {
    const uint8_t *p = buf + (size_t)shoff + (size_t)i * 64;
    sh[i].name = rd32(p);
    sh[i].type = rd32(p + 4);
    sh[i].flags = rd64(p + 8);
    sh[i].offset = rd64(p + 24);
    sh[i].size = rd64(p + 32);
    sh[i].link = rd32(p + 40);
    sh[i].info = rd32(p + 44);
    sh[i].addralign = rd64(p + 48);
    sh[i].entsize = rd64(p + 56);
  }
  itext = elf_find_section(buf, size, sh, shnum, shstrndx, ".text");
  idata = elf_find_section(buf, size, sh, shnum, shstrndx, ".data");
  itdata = elf_find_section(buf, size, sh, shnum, shstrndx, ".tdata");
  itbss = elf_find_section(buf, size, sh, shnum, shstrndx, ".tbss");
  irtext = elf_find_section(buf, size, sh, shnum, shstrndx, ".rela.text");
  irtdata = elf_find_section(buf, size, sh, shnum, shstrndx, ".rela.tdata");
  isym = elf_find_section(buf, size, sh, shnum, shstrndx, ".symtab");
  istr = elf_find_section(buf, size, sh, shnum, shstrndx, ".strtab");
  ishstr = elf_find_section(buf, size, sh, shnum, shstrndx, ".shstrtab");
  CHECK(itext > 0 && idata > 0 && itdata > 0 && itbss > 0);
  CHECK(irtext > 0 && irtdata > 0);
  CHECK(isym > 0 && istr > 0 && ishstr == (int)shstrndx);

  CHECK(sh[itdata].type == 1 && sh[itdata].flags == 0x403);
  CHECK(sh[itdata].addralign == 8 && sh[itdata].size == 16);
  CHECK(memcmp(buf + (size_t)sh[itdata].offset, tdata_bytes, 16) == 0);
  CHECK(sh[itbss].type == 8 && sh[itbss].flags == 0x403);
  CHECK(sh[itbss].addralign == 16 && sh[itbss].size == 8);
  CHECK(sh[irtext].type == 4 && sh[irtext].flags == 0x40);
  CHECK(sh[irtext].info == (uint32_t)itext &&
        sh[irtext].size == 4u * 24u && sh[irtext].entsize == 24);
  CHECK(sh[irtdata].type == 4 && sh[irtdata].info == (uint32_t)itdata &&
        sh[irtdata].size == 24 && sh[irtdata].entsize == 24);
  CHECK(sh[irtext].link == (uint32_t)isym);
  CHECK(sh[irtdata].link == (uint32_t)isym);

  strtab = buf + (size_t)sh[istr].offset;
  nsyms = (size_t)(sh[isym].size / 24);
  CHECK(nsyms > 0 && nsyms <= 32);
  for (i = 0; i < (uint32_t)nsyms; i++) {
    const uint8_t *p = buf + (size_t)sh[isym].offset + (size_t)i * 24;
    syms[i].name_off = rd32(p);
    syms[i].info = p[4];
    syms[i].other = p[5];
    syms[i].shndx = rd16(p + 6);
    syms[i].value = rd64(p + 8);
    syms[i].size = rd64(p + 16);
  }
  tls_global_sym = check_elf_symbol(syms, nsyms, strtab, "tls_global", 1, 6,
                                    (uint16_t)itdata, 0, 4);
  tls_local_sym = check_elf_symbol(syms, nsyms, strtab, "tls_local", 0, 6,
                                   (uint16_t)itdata, 4, 4);
  tls_zero_sym = check_elf_symbol(syms, nsyms, strtab, "tls_zero", 1, 6,
                                  (uint16_t)itbss, 0, 8);
  ext_tls_sym = check_elf_symbol(syms, nsyms, strtab, "ext_tls", 1, 6, 0, 0,
                                 0);
  data_sym_idx = check_elf_symbol(syms, nsyms, strtab, "data_sym", 1, 1,
                                  (uint16_t)idata, 0, 8);
  CHECK(ext_tls_sym > 0 && data_sym_idx > 0);

  read_elf_rela(buf + (size_t)sh[irtext].offset, 0, &off, &sym_index, &type,
                &addend);
  CHECK(off == 0 && type == 23 && (int)sym_index == tls_global_sym &&
        addend == 0);
  read_elf_rela(buf + (size_t)sh[irtext].offset, 1, &off, &sym_index, &type,
                &addend);
  CHECK(off == 4 && type == 23 && (int)sym_index == tls_local_sym &&
        addend == 0);
  read_elf_rela(buf + (size_t)sh[irtext].offset, 2, &off, &sym_index, &type,
                &addend);
  CHECK(off == 8 && type == 23 && (int)sym_index == tls_zero_sym &&
        addend == 0);
  read_elf_rela(buf + (size_t)sh[irtext].offset, 3, &off, &sym_index, &type,
                &addend);
  CHECK(off == 12 && type == 23 && (int)sym_index == ext_tls_sym &&
        addend == 0);
  read_elf_rela(buf + (size_t)sh[irtdata].offset, 0, &off, &sym_index, &type,
                &addend);
  CHECK(off == 8 && type == 1 && (int)sym_index == data_sym_idx &&
        addend == 4);

  free(buf);
  remove(path);
}

static void test_find_symbol(void) {
  X86Object *obj;
  X86SymbolId global_id;
  X86SymbolId local_id;
  X86SymbolId id;
  X86SymbolId found;

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\xC3", 1) == 0);
  CHECK(x86_object_add_symbol(obj, "defined_global", X86_SECTION_TEXT, 0, 1,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_GLOBAL,
                              &global_id) == 0);
  CHECK(x86_object_add_symbol(obj, "defined_local", X86_SECTION_TEXT, 0, 0,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_LOCAL,
                              &local_id) == 0);
  CHECK(x86_object_add_undefined(obj, "undefined_ext", &id) == 0);
  CHECK(x86_object_add_undefined_tls(obj, "undefined_tls", &id) == 0);
  /* Defined symbols match regardless of binding; the first defined symbol
   * with the given name wins. */
  CHECK(x86_object_find_symbol(obj, "defined_global", &found) == 0);
  CHECK(found == global_id);
  CHECK(x86_object_find_symbol(obj, "defined_local", &found) == 0);
  CHECK(found == local_id);
  CHECK(x86_object_add_symbol(obj, "defined_global", X86_SECTION_TEXT, 0, 0,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_LOCAL,
                              &id) == 0);
  CHECK(x86_object_find_symbol(obj, "defined_global", &found) == 0);
  CHECK(found == global_id);
  /* Undefined symbols are not defined, so they never match. */
  CHECK(x86_object_find_symbol(obj, "undefined_ext", &found) == 1);
  CHECK(x86_object_find_symbol(obj, "undefined_tls", &found) == 1);
  CHECK(x86_object_find_symbol(obj, "no_such_symbol", &found) == 1);
  CHECK(x86_object_find_symbol(NULL, "defined_global", &found) == -1);
  CHECK(x86_object_find_symbol(obj, NULL, &found) == -1);
  CHECK(x86_object_find_symbol(obj, "", &found) == -1);
  CHECK(x86_object_find_symbol(obj, "defined_global", NULL) == -1);
  /* Defined TLS symbols are found like any other defined symbol. */
  CHECK(x86_object_add_symbol(obj, "tls_var", X86_SECTION_TDATA, 0, 0,
                              X86_SYMBOL_TLS, X86_SYMBOL_GLOBAL,
                              &id) == 0);
  CHECK(x86_object_find_symbol(obj, "tls_var", &found) == 0);
  CHECK(found == id);
  x86_object_free(obj);
}

static void test_section_sizes(void) {
  X86Object *obj;
  uint64_t size;
  const char *error;

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  size = UINT64_C(0x123456789abcdef);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, &size) == 0 &&
        size == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_BSS, &size) == 0 &&
        size == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "abc", 3) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, &size) == 0 &&
        size == 3);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 16) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, &size) == 0 &&
        size == 16);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 8) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, &size) == 0 &&
        size == 16);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS, 24) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_BSS, &size) == 0 &&
        size == 24);
  CHECK(x86_object_section_align(obj, X86_SECTION_BSS, 16) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_BSS, &size) == 0 &&
        size == 32);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TBSS, 5) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_TBSS, 8) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_TBSS, &size) == 0 &&
        size == 8);
  CHECK(x86_object_error(obj) == NULL);

  size = 99;
  CHECK(x86_object_section_size(NULL, X86_SECTION_TEXT, &size) == -1 &&
        size == 99);
  CHECK(x86_object_section_size(obj, X86_SECTION_COUNT, &size) == -1 &&
        size == 99);
  CHECK(x86_object_section_size(obj, (X86Section)-1, &size) == -1 &&
        size == 99);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, NULL) == -1);
  CHECK(x86_object_error(obj) == NULL);

  size = 7;
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 3) == -1);
  error = x86_object_error(obj);
  CHECK(error != NULL);
  CHECK(x86_object_section_size(obj, X86_SECTION_TEXT, &size) == 0 &&
        size == 16);
  CHECK(x86_object_error(obj) == error);
  CHECK(x86_object_section_size(obj, X86_SECTION_COUNT, &size) == -1 &&
        size == 16);
  CHECK(x86_object_error(obj) == error);
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS, 8) == 0);
  CHECK(x86_object_section_align(obj, X86_SECTION_BSS, 16) == 0);
  CHECK(x86_object_section_size(obj, X86_SECTION_BSS, &size) == 0 &&
        size == 16);
  x86_object_free(obj);
}

static void test_rejections(void) {
  char path[512];
  X86Object *obj;
  X86SymbolId id;

  CHECK(x86_object_new((X86ObjectFormat)2) == NULL);
  x86_object_free(NULL);
  CHECK(x86_object_error(NULL) != NULL);
  CHECK(x86_object_write(NULL, "x") == -1);
  CHECK(x86_object_section_reserve(NULL, X86_SECTION_TEXT, 1) == -1);

  temp_path(path, sizeof path, "reject.o");
  remove(path);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_append(obj, (X86Section)9, "x", 1) == -1);
  CHECK_ERROR_CONTAINS(obj, "section");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, NULL, 1) == -1);
  CHECK_ERROR_CONTAINS(obj, "null");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_BSS, "\x01", 1) == -1);
  CHECK_ERROR_CONTAINS(obj, ".bss");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_BSS, "\x00\x00", 2) == 0);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\xC3", 1) == 0);
  {
    const char *before;
    CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, UINT64_MAX) == -1);
    CHECK_ERROR_CONTAINS(obj, "overflow");
    before = x86_object_error(obj);
    CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\x90", 1) == -1);
    CHECK(x86_object_error(obj) == before);
  }
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 0) == -1);
  CHECK_ERROR_CONTAINS(obj, "alignment");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 3) == -1);
  CHECK_ERROR_CONTAINS(obj, "alignment");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_align(obj, X86_SECTION_TEXT, 16384) == -1);
  CHECK_ERROR_CONTAINS(obj, "alignment");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_set_flags(obj, X86_SECTION_TEXT, 0x80) == -1);
  CHECK_ERROR_CONTAINS(obj, "flags");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_set_flags(obj, X86_SECTION_BSS,
                                     X86_SECTION_FLAG_ALLOC |
                                         X86_SECTION_FLAG_EXEC) == -1);
  CHECK_ERROR_CONTAINS(obj, "flags");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, NULL, X86_SECTION_TEXT, 0, 0,
                              X86_SYMBOL_DATA, X86_SYMBOL_LOCAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "name");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "", X86_SECTION_TEXT, 0, 0,
                              X86_SYMBOL_DATA, X86_SYMBOL_LOCAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "name");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "bad", (X86Section)9, 0, 0,
                              X86_SYMBOL_DATA, X86_SYMBOL_LOCAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "section");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "bad", X86_SECTION_TEXT, UINT64_MAX, 1,
                              X86_SYMBOL_DATA, X86_SYMBOL_LOCAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "overflow");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "bad", X86_SECTION_TEXT, 0, 0,
                              (X86SymbolKind)3, X86_SYMBOL_LOCAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "kind");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "bad", X86_SECTION_TEXT, 0, 0,
                              X86_SYMBOL_DATA, (X86SymbolBinding)2, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "binding");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_undefined(obj, NULL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "name");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\x01", 1) == 0);
  CHECK(x86_object_add_symbol(obj, "outside", X86_SECTION_TEXT, 2, 0,
                              X86_SYMBOL_DATA, X86_SYMBOL_LOCAL, &id) == 0);
  CHECK(x86_object_write(obj, path) == -1);
  CHECK_ERROR_CONTAINS(obj, "outside");
  CHECK(!file_exists(path));
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\x01\x02\x03\x04",
                                  4) == 0);
  CHECK(x86_object_add_symbol(obj, "x", X86_SECTION_TEXT, 0, 1,
                              X86_SYMBOL_DATA, X86_SYMBOL_GLOBAL, &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_ABS64, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, "past end");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS, 8) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_BSS, 0, X86_RELOC_ABS64, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, ".bss");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TBSS, 8) == 0);
  CHECK(x86_object_add_undefined_tls(obj, "ext_tls", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TBSS, 0, X86_RELOC_TPOFF32, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, ".tbss");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TDATA, "abcd", 4) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_add_symbol(obj, "tls", X86_SECTION_TDATA, 0, 4,
                              X86_SYMBOL_TLS, X86_SYMBOL_GLOBAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_add_undefined_tls(obj, "tls", &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "tls", X86_SECTION_TEXT, 0, 4,
                              X86_SYMBOL_TLS, X86_SYMBOL_GLOBAL, &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_add_symbol(obj, "plain", X86_SECTION_TDATA, 0, 0,
                              X86_SYMBOL_DATA, X86_SYMBOL_GLOBAL,
                              &id) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_TEXT,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_EXEC |
                X86_SECTION_FLAG_CODE | X86_SECTION_FLAG_TLS) == -1);
  CHECK_ERROR_CONTAINS(obj, "flags");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_set_flags(obj, X86_SECTION_TDATA,
                                     X86_SECTION_FLAG_ALLOC |
                                         X86_SECTION_FLAG_WRITE) == -1);
  CHECK_ERROR_CONTAINS(obj, "flags");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_TBSS,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE |
                X86_SECTION_FLAG_TLS | X86_SECTION_FLAG_EXEC) == -1);
  CHECK_ERROR_CONTAINS(obj, "flags");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TBSS, "\x01", 1) == -1);
  CHECK_ERROR_CONTAINS(obj, ".tbss");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TDATA, 4) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_align(obj, X86_SECTION_TBSS, 8) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_set_flags(
            obj, X86_SECTION_TDATA,
            X86_SECTION_FLAG_ALLOC | X86_SECTION_FLAG_WRITE |
                X86_SECTION_FLAG_TLS) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 4) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_TPOFF32, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, "TPOFF32");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 8) == 0);
  CHECK(x86_object_add_section_reloc(obj, X86_SECTION_TEXT, 0,
                                     X86_RELOC_ABS64, X86_SECTION_TDATA,
                                     0) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);
  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 8) == 0);
  CHECK(x86_object_add_section_reloc(obj, X86_SECTION_TEXT, 0,
                                     X86_RELOC_ABS64, X86_SECTION_TBSS,
                                     0) == -1);
  CHECK_ERROR_CONTAINS(obj, "TLS");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\x00\x00\x00\x00",
                                  4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PC32,
                             X86_SYMBOL_NONE, 0) == -1);
  CHECK_ERROR_CONTAINS(obj, "symbol");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\x00\x00\x00\x00",
                                  4) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, (X86RelocKind)9, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, "kind");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 16) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PC32, id,
                             0) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 2, X86_RELOC_PC32, id,
                             0) == -1);
  CHECK_ERROR_CONTAINS(obj, "overlapping");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 4) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PLT32, id,
                             -4) == -1);
  CHECK_ERROR_CONTAINS(obj, "PLT32");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 4) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PC32, id,
                             INT32_MAX) == -1);
  CHECK_ERROR_CONTAINS(obj, "addend");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 4) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PC32, id,
                             (int64_t)INT32_MIN - 5) == -1);
  CHECK_ERROR_CONTAINS(obj, "addend");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_TEXT, 8) == 0);
  CHECK(x86_object_add_undefined(obj, "ext", &id) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 0, X86_RELOC_PC32, id,
                             (int64_t)INT32_MAX - 4) == 0);
  CHECK(x86_object_add_reloc(obj, X86_SECTION_TEXT, 4, X86_RELOC_PC32, id,
                             (int64_t)INT32_MIN - 4) == 0);
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_reserve(obj, X86_SECTION_BSS,
                                   UINT64_C(0x100000000)) == 0);
  CHECK(x86_object_write(obj, path) == -1);
  CHECK_ERROR_CONTAINS(obj, "32-bit");
  CHECK(!file_exists(path));
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_write(obj, NULL) == -1);
  CHECK_ERROR_CONTAINS(obj, "path");
  x86_object_free(obj);

  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, "\xC3", 1) == 0);
  temp_path(path, sizeof path, "no_such_directory/out.o");
  remove(path);
  CHECK(x86_object_write(obj, path) == -1);
  CHECK_ERROR_CONTAINS(obj, "cannot open");
  CHECK(!file_exists(path));
  x86_object_free(obj);
}

int main(void) {
  test_elf();
  test_coff();
  test_custom_flags();
  test_elf_tls();
  test_find_symbol();
  test_section_sizes();
  test_rejections();
  puts("x86_object tests passed");
  return 0;
}
