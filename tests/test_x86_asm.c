#include "qcc/x86_asm.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/llir.h"
#include "qcc/x86_object.h"

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static uint16_t rd16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p) {
  return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

typedef struct {
  uint8_t *data;
  size_t size;
  uint64_t shoff;
  uint16_t shentsize;
  uint16_t shnum;
  uint16_t shstrndx;
} Elf;

static void temp_path(char *out, size_t cap, const char *name) {
  const char *dir = getenv("TEMP");
  int written;
  if (!dir || !*dir)
    dir = getenv("TMP");
  if (!dir || !*dir)
    dir = getenv("TMPDIR");
  if (!dir || !*dir)
    dir = ".";
  written = snprintf(out, cap, "%s/qcc_x86_asm_%s", dir, name);
  CHECK(written > 0 && (size_t)written < cap);
}

static void elf_read(const char *path, Elf *e) {
  FILE *file = fopen(path, "rb");
  long end;
  CHECK(file != NULL);
  CHECK(fseek(file, 0, SEEK_END) == 0);
  end = ftell(file);
  CHECK(end > 0);
  CHECK(fseek(file, 0, SEEK_SET) == 0);
  e->data = malloc((size_t)end);
  CHECK(e->data != NULL);
  CHECK(fread(e->data, 1, (size_t)end, file) == (size_t)end);
  CHECK(fclose(file) == 0);
  e->size = (size_t)end;
  CHECK(e->size >= 64);
  CHECK(e->data[0] == 0x7f && e->data[1] == 'E' && e->data[2] == 'L' &&
        e->data[3] == 'F');
  CHECK(e->data[4] == 2 && e->data[5] == 1);
  e->shoff = rd64(e->data + 40);
  e->shentsize = rd16(e->data + 58);
  e->shnum = rd16(e->data + 60);
  e->shstrndx = rd16(e->data + 62);
  CHECK(e->shentsize == 64);
  CHECK(e->shoff + (uint64_t)e->shnum * e->shentsize <= e->size);
}

static void elf_free(Elf *e) {
  free(e->data);
  e->data = NULL;
}

static const uint8_t *shdr(const Elf *e, int idx) {
  CHECK(idx >= 0 && idx < (int)e->shnum);
  return e->data + e->shoff + (uint64_t)idx * e->shentsize;
}

static const char *sh_name(const Elf *e, int idx) {
  const uint8_t *shstr = shdr(e, e->shstrndx);
  uint64_t off = rd64(shstr + 24);
  uint64_t size = rd64(shstr + 32);
  uint32_t name_off = rd32(shdr(e, idx) + 0);
  CHECK((uint64_t)name_off < size);
  CHECK(off + name_off < e->size);
  return (const char *)(e->data + off + name_off);
}

static int find_section(const Elf *e, const char *name) {
  int i;
  for (i = 0; i < (int)e->shnum; i++) {
    if (strcmp(sh_name(e, i), name) == 0)
      return i;
  }
  return -1;
}

static const uint8_t *section_data(const Elf *e, int idx, size_t *len) {
  const uint8_t *sh = shdr(e, idx);
  uint64_t off = rd64(sh + 24);
  uint64_t size = rd64(sh + 32);
  CHECK(off + size <= e->size);
  if (len)
    *len = (size_t)size;
  return e->data + off;
}

static int sym_count(const Elf *e, int symtab) {
  const uint8_t *sh = shdr(e, symtab);
  uint64_t size = rd64(sh + 32);
  uint64_t entsize = rd64(sh + 56);
  CHECK(entsize == 24);
  return (int)(size / entsize);
}

static const uint8_t *sym_entry(const Elf *e, int symtab, int idx) {
  size_t len = 0;
  const uint8_t *symdata = section_data(e, symtab, &len);
  CHECK(idx >= 1 && idx < sym_count(e, symtab));
  CHECK((size_t)(idx + 1) * 24 <= len);
  return symdata + (size_t)idx * 24;
}

static const char *sym_name(const Elf *e, int symtab, int idx) {
  const uint8_t *sym = sym_entry(e, symtab, idx);
  uint32_t name_off = rd32(sym + 0);
  uint64_t str_off = rd64(shdr(e, symtab) + 24);
  uint64_t link = rd32(shdr(e, symtab) + 40);
  const uint8_t *strsh = shdr(e, (int)link);
  uint64_t off = rd64(strsh + 24);
  uint64_t size = rd64(strsh + 32);
  CHECK((uint64_t)name_off < size);
  CHECK(off + name_off < e->size);
  (void)str_off;
  return (const char *)(e->data + off + name_off);
}

static int find_sym(const Elf *e, int symtab, const char *name) {
  int i;
  for (i = 1; i < sym_count(e, symtab); i++) {
    if (strcmp(sym_name(e, symtab, i), name) == 0)
      return i;
  }
  return -1;
}

static void check_bytes(const uint8_t *got, size_t got_len,
                        const uint8_t *want, size_t want_len) {
  size_t i;
  if (got_len != want_len) {
    fprintf(stderr, "FAIL byte length %zu, expected %zu\n", got_len,
            want_len);
    exit(1);
  }
  for (i = 0; i < got_len; i++) {
    if (got[i] != want[i]) {
      fprintf(stderr, "FAIL byte %zu = 0x%02x, expected 0x%02x\n", i,
              (unsigned)got[i], (unsigned)want[i]);
      exit(1);
    }
  }
}

static void make_module(IrModule *m, IrAsmHelper *helpers, size_t count) {
  size_t i;
  memset(m, 0, sizeof *m);
  for (i = 0; i < count; i++) {
    if (i > 0)
      helpers[i - 1].next = &helpers[i];
  }
  m->asm_first = &helpers[0];
  m->asm_last = &helpers[count - 1];
}

static const char *wrapper_body =
    "\t.text\n"
    "\t.local __qcc_asm_0\n"
    "\t.type __qcc_asm_0, @function\n"
    "__qcc_asm_0:\n"
    "\tpushq %rbp\n"
    "\tmovq %rsp, %rbp\n"
    "\tpushq %rbx\n"
    "\tpushq %r12\n"
    "\tpushq %r13\n"
    "\tpushq %r14\n"
    "\tpushq %r15\n"
    "\tsubq $8, %rsp\n"
    "\tmovq %rdi, -48(%rbp)\n"
    "\tmovq %rdi, %r11\n"
    "\tmovl 8(%r11), %edx\n"
    "leal 1(%edx), %eax\n"
    "\tmovq -48(%rbp), %r11\n"
    "\tmovl %eax, 0(%r11)\n"
    "\taddq $8, %rsp\n"
    "\tpopq %r15\n"
    "\tpopq %r14\n"
    "\tpopq %r13\n"
    "\tpopq %r12\n"
    "\tpopq %rbx\n"
    "\tleave\n"
    "\tret\n";

static void test_wrapper(void) {
  static const uint8_t expected[] = {
      0x55, 0x48, 0x89, 0xe5, 0x53, 0x41, 0x54, 0x41, 0x55, 0x41,
      0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x08, 0x48, 0x89, 0x7d,
      0xd0, 0x49, 0x89, 0xfb, 0x41, 0x8b, 0x53, 0x08, 0x8d, 0x42,
      0x01, 0x4c, 0x8b, 0x5d, 0xd0, 0x41, 0x89, 0x03, 0x48, 0x83,
      0xc4, 0x08, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c,
      0x5b, 0xc9, 0xc3};
  char path[256];
  IrModule m;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab, sym;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_0";
  h[0].body = (char *)wrapper_body;
  make_module(&m, h, 1);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  if (x86_assemble_helpers(obj, &m, &err) != 0) {
    fprintf(stderr, "wrapper assemble error: %s\n", err ? err : "<null>");
    exit(1);
  }
  CHECK(err == NULL);
  temp_path(path, sizeof path, "wrapper.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  CHECK(text >= 0);
  {
    size_t len = 0;
    const uint8_t *bytes = section_data(&elf, text, &len);
    check_bytes(bytes, len, expected, sizeof expected);
  }
  symtab = find_section(&elf, ".symtab");
  CHECK(symtab >= 0);
  sym = find_sym(&elf, symtab, "__qcc_asm_0");
  CHECK(sym > 0);
  {
    const uint8_t *se = sym_entry(&elf, symtab, sym);
    CHECK((rd16(se + 6)) == (uint16_t)text);
    CHECK(rd64(se + 8) == 0);
    CHECK(rd64(se + 16) == sizeof expected);
    CHECK((se[4] >> 4) == 0); /* STB_LOCAL */
    CHECK((se[4] & 0xf) == 2); /* STT_FUNC */
  }
  elf_free(&elf);
  remove(path);
}

static void test_extended_ops_and_relocs(void) {
  static const char body1[] =
      "# mixed instructions\n"
      "\t.text\n"
      "\t.local __qcc_asm_1\n"
      "\t.type __qcc_asm_1, @function\n"
      "__qcc_asm_1:\n"
      "\tincq %r12\n"
      "\tdecl %eax\n"
      "\tdecb %al\n"
      "\tmovl (%rbx,%rcx,4), %eax\n"
      "\tmovq ext_data(%rip), %rax\n"
      "\tleal (%edx,%ecx), %eax\n"
      "\tcmpl $0, %eax\n"
      "\tje .Ldone\n"
      "\taddl $1, %eax\n"
      ".Ldone:\n"
      "\tcall ext_fn\n"
      "\tmovq $sym2, %r8\n"
      "\tnop\n"
      "\tleave\n"
      "\tret\n";
  static const char body2[] =
      "\t.text\n"
      "\t.globl __qcc_asm_2\n"
      "\t.type __qcc_asm_2, @function\n"
      "__qcc_asm_2:\n"
      "\tjmp __qcc_asm_1\n";
  static const uint8_t expected1[] = {
      0x49, 0xff, 0xc4,
      0xff, 0xc8,
      0xfe, 0xc8,
      0x8b, 0x04, 0x8b,
      0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
      0x8d, 0x04, 0x0a,
      0x83, 0xf8, 0x00,
      0x0f, 0x84, 0x03, 0x00, 0x00, 0x00,
      0x83, 0xc0, 0x01,
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0x49, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x90, 0xc9, 0xc3};
  static const uint8_t expected2[] = {0xe9, 0x00, 0x00, 0x00, 0x00};
  char path[256];
  IrModule m;
  IrAsmHelper h[2];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab, rela;
  int s1, s2, s_ext_data, s_ext_fn, s_sym2;
  size_t text_len = 0;
  const uint8_t *text_bytes;
  size_t rela_len = 0;
  const uint8_t *rela_bytes;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_1";
  h[0].body = (char *)body1;
  h[1].name = (char *)"__qcc_asm_2";
  h[1].body = (char *)body2;
  make_module(&m, h, 2);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
  CHECK(err == NULL);
  temp_path(path, sizeof path, "extended.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  CHECK(text >= 0);
  text_bytes = section_data(&elf, text, &text_len);
  CHECK(text_len == 64 + sizeof expected2);
  check_bytes(text_bytes, sizeof expected1, expected1, sizeof expected1);
  check_bytes(text_bytes + 64, sizeof expected2, expected2,
              sizeof expected2);
  symtab = find_section(&elf, ".symtab");
  CHECK(symtab >= 0);
  s1 = find_sym(&elf, symtab, "__qcc_asm_1");
  s2 = find_sym(&elf, symtab, "__qcc_asm_2");
  s_ext_data = find_sym(&elf, symtab, "ext_data");
  s_ext_fn = find_sym(&elf, symtab, "ext_fn");
  s_sym2 = find_sym(&elf, symtab, "sym2");
  CHECK(s1 > 0 && s2 > 0 && s_ext_data > 0 && s_ext_fn > 0 && s_sym2 > 0);
  CHECK(rd64(sym_entry(&elf, symtab, s1) + 8) == 0);
  CHECK(rd64(sym_entry(&elf, symtab, s1) + 16) ==
        sizeof expected1);
  CHECK((sym_entry(&elf, symtab, s1)[4] >> 4) == 0);
  CHECK(rd64(sym_entry(&elf, symtab, s2) + 8) == 64);
  CHECK(rd64(sym_entry(&elf, symtab, s2) + 16) == sizeof expected2);
  CHECK((sym_entry(&elf, symtab, s2)[4] >> 4) == 1); /* STB_GLOBAL */
  CHECK(rd16(sym_entry(&elf, symtab, s_ext_data) + 6) == 0);
  CHECK(rd16(sym_entry(&elf, symtab, s_ext_fn) + 6) == 0);
  CHECK(rd16(sym_entry(&elf, symtab, s_sym2) + 6) == 0);
  rela = find_section(&elf, ".rela.text");
  CHECK(rela >= 0);
  rela_bytes = section_data(&elf, rela, &rela_len);
  CHECK(rela_len == 4 * 24);
  {
    struct {
      uint64_t off;
      int sym;
      uint32_t type;
      int64_t addend;
    } want[4] = {
        {13, s_ext_data, 2, -4},
        {33, s_ext_fn, 2, -4},
        {39, s_sym2, 1, 0},
        {65, s1, 2, -4},
    };
    size_t i;
    for (i = 0; i < 4; i++) {
      const uint8_t *r = rela_bytes + i * 24;
      uint64_t info = rd64(r + 8);
      CHECK(rd64(r + 0) == want[i].off);
      CHECK((int)(info >> 32) == want[i].sym);
      CHECK((uint32_t)(info & 0xffffffffu) == want[i].type);
      CHECK((int64_t)rd64(r + 16) == want[i].addend);
    }
  }
  elf_free(&elf);
  remove(path);
}

static void test_no_label_and_coff(void) {
  static const char body[] = "\tnop\n";
  char path[256];
  IrModule m;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab, sym;
  size_t len = 0;
  const uint8_t *bytes;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"tiny";
  h[0].body = (char *)body;
  make_module(&m, h, 1);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
  temp_path(path, sizeof path, "tiny.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  symtab = find_section(&elf, ".symtab");
  CHECK(text >= 0 && symtab >= 0);
  bytes = section_data(&elf, text, &len);
  CHECK(len == 1 && bytes[0] == 0x90);
  sym = find_sym(&elf, symtab, "tiny");
  CHECK(sym > 0);
  CHECK(rd64(sym_entry(&elf, symtab, sym) + 8) == 0);
  CHECK(rd64(sym_entry(&elf, symtab, sym) + 16) == 1);
  elf_free(&elf);
  remove(path);

  obj = x86_object_new(X86_OBJECT_COFF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
  temp_path(path, sizeof path, "tiny_coff.obj");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  remove(path);
}

static int count_syms(const Elf *e, int symtab, const char *name) {
  int i;
  int n = 0;
  for (i = 1; i < sym_count(e, symtab); i++) {
    if (strcmp(sym_name(e, symtab, i), name) == 0)
      n++;
  }
  return n;
}

static void test_sse_ops(void) {
  static const char body[] =
      "\t.text\n"
      "\t.local __qcc_asm_sse\n"
      "\t.type __qcc_asm_sse, @function\n"
      "__qcc_asm_sse:\n"
      "\tmovss flt32(%rip), %xmm0\n"
      "\tmovss %xmm0, %xmm1\n"
      "\tmovsd %xmm1, (%rbx)\n"
      "\taddss %xmm1, %xmm0\n"
      "\taddsd (%rax), %xmm3\n"
      "\tucomiss %xmm0, %xmm0\n"
      "\txorps %xmm0, %xmm1\n"
      "\txorpd %xmm7, %xmm7\n"
      "\tret\n";
  static const uint8_t expected[] = {
      0xf3, 0x0f, 0x10, 0x05, 0x00, 0x00, 0x00, 0x00,
      0xf3, 0x0f, 0x10, 0xc8,
      0xf2, 0x0f, 0x11, 0x0b,
      0xf3, 0x0f, 0x58, 0xc1,
      0xf2, 0x0f, 0x58, 0x18,
      0x0f, 0x2e, 0xc0,
      0x0f, 0x57, 0xc8,
      0x66, 0x0f, 0x57, 0xff,
      0xc3};
  char path[256];
  IrModule m;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab, rela, s_flt;
  size_t len = 0, rela_len = 0;
  const uint8_t *bytes, *rela_bytes;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_sse";
  h[0].body = (char *)body;
  make_module(&m, h, 1);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
  CHECK(err == NULL);
  temp_path(path, sizeof path, "sse.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  CHECK(text >= 0);
  bytes = section_data(&elf, text, &len);
  check_bytes(bytes, len, expected, sizeof expected);
  symtab = find_section(&elf, ".symtab");
  s_flt = find_sym(&elf, symtab, "flt32");
  CHECK(s_flt > 0);
  CHECK(count_syms(&elf, symtab, "flt32") == 1);
  rela = find_section(&elf, ".rela.text");
  CHECK(rela >= 0);
  rela_bytes = section_data(&elf, rela, &rela_len);
  CHECK(rela_len == 24);
  CHECK(rd64(rela_bytes + 0) == 4); /* disp32 field of the movss load */
  CHECK((int)(rd64(rela_bytes + 8) >> 32) == s_flt);
  CHECK((uint32_t)(rd64(rela_bytes + 8) & 0xffffffffu) == 2);
  CHECK((int64_t)rd64(rela_bytes + 16) == -4);
  elf_free(&elf);
  remove(path);
}

static void test_misc_encoding(void) {
  static const char body[] =
      "\t.text\n"
      "\t.local __qcc_asm_misc\n"
      "\t.type __qcc_asm_misc, @function\n"
      "__qcc_asm_misc:\n"
      "\tmovl $010, %eax\n"
      "\tmovl $-010, %eax\n"
      "\tmovl 020(%rax), %edx\n"
      "\tmovzbl (%rax), %edx\n"
      "\tmovsbl (%rax), %edx\n"
      "\tmovslq (%rax), %r11\n"
      "\tmovzwq (%rax), %r8\n"
      "\tsete %al\n"
      "\tsetne (%rax)\n"
      "\tshll %cl, %eax\n"
      "\tshrq $1, %r9\n"
      "\tsarl $2, (%rax)\n"
      "\timull %eax, %ebx\n"
      "\timulq $5, %rax, %rbx\n"
      "\timull (%rax), %edx\n"
      "\timull %eax\n"
      "\txchgl %eax, %ebx\n"
      "\ttestl %eax, %ebx\n"
      "\tnegl %eax\n"
      "\tnotl (%rax)\n"
      "\tdivq %rbx\n"
      "\tidivl %ecx\n"
      "\tcqto\n"
      "\tcltd\n"
      "\tpushq $-1\n"
      "\tpushq $1000\n"
      "\tpopq (%rax)\n"
      "\tret $8\n"
      "\tcall *%rax\n"
      "\tjmp *%rax\n"
      "\tcall *(%rax)\n"
      "\tleaq (%rax,%rcx,8), %rdx\n"
      "\tleaq -16(%rbp), %rsp\n"
      ".Lback:\n"
      "\tjmp .Lback\n"
      "\tret\n";
  static const uint8_t expected[] = {
      0xb8, 0x08, 0x00, 0x00, 0x00,
      0xb8, 0xf8, 0xff, 0xff, 0xff,
      0x8b, 0x50, 0x10,
      0x0f, 0xb6, 0x10,
      0x0f, 0xbe, 0x10,
      0x4c, 0x63, 0x18,
      0x4c, 0x0f, 0xb7, 0x00,
      0x0f, 0x94, 0xc0,
      0x0f, 0x95, 0x00,
      0xd3, 0xe0,
      0x49, 0xc1, 0xe9, 0x01,
      0xc1, 0x38, 0x02,
      0x0f, 0xaf, 0xd8,
      0x48, 0x6b, 0xd8, 0x05,
      0x0f, 0xaf, 0x10,
      0xf7, 0xe8,
      0x87, 0xc3,
      0x85, 0xc3,
      0xf7, 0xd8,
      0xf7, 0x10,
      0x48, 0xf7, 0xf3,
      0xf7, 0xf9,
      0x48, 0x99,
      0x99,
      0x6a, 0xff,
      0x68, 0xe8, 0x03, 0x00, 0x00,
      0x8f, 0x00,
      0xc2, 0x08, 0x00,
      0xff, 0xd0,
      0xff, 0xe0,
      0xff, 0x10,
      0x48, 0x8d, 0x14, 0xc8,
      0x48, 0x8d, 0x65, 0xf0,
      0xe9, 0xfb, 0xff, 0xff, 0xff,
      0xc3};
  char path[256];
  IrModule m;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab;
  size_t len = 0;
  const uint8_t *bytes;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_misc";
  h[0].body = (char *)body;
  make_module(&m, h, 1);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
  CHECK(err == NULL);
  temp_path(path, sizeof path, "misc.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  CHECK(text >= 0);
  bytes = section_data(&elf, text, &len);
  check_bytes(bytes, len, expected, sizeof expected);
  symtab = find_section(&elf, ".symtab");
  CHECK(symtab >= 0);
  CHECK(find_sym(&elf, symtab, "__qcc_asm_misc") > 0);
  /* The backward jmp resolved locally: no relocation section at all. */
  CHECK(find_section(&elf, ".rela.text") == -1);
  elf_free(&elf);
  remove(path);
}

static void test_helpers_at(void) {
  static const char body[] =
      "\t.text\n"
      "\t.type __qcc_asm_at, @function\n"
      "__qcc_asm_at:\n"
      "\tcall defined_fn\n"
      "\tmovq ext_data(%rip), %rax\n"
      "\tret\n";
  static const uint8_t expected[] = {
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
      0xc3};
  char path[256];
  IrModule m;
  IrModule empty;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  Elf elf;
  int text, symtab, rela, s_at, s_def, s_ext;
  uint64_t out_size = 0;
  uint8_t filler[30];
  X86SymbolId def_id = 0;
  size_t i, len = 0, rela_len = 0;
  const uint8_t *bytes, *rela_bytes;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_at";
  h[0].body = (char *)body;
  make_module(&m, h, 1);
  for (i = 0; i < sizeof filler; i++)
    filler[i] = 0x90;

  /* Empty module passthrough: out size echoes the requested offset. */
  memset(&empty, 0, sizeof empty);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers_at(obj, &empty, 77, &out_size, &err) == 0);
  CHECK(err == NULL && out_size == 77);
  x86_object_free(obj);

  /* NULL arguments fail closed with a diagnostic. */
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_assemble_helpers_at(NULL, &m, 0, NULL, &err) == -1);
  CHECK(err != NULL && strstr(err, "object") != NULL);
  CHECK(x86_assemble_helpers_at(obj, NULL, 0, NULL, &err) == -1);
  CHECK(err != NULL && strstr(err, "module") != NULL);
  x86_object_free(obj);

  /* Helpers appended after 30 bytes of existing .text: aligned to 32. */
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  CHECK(x86_object_section_append(obj, X86_SECTION_TEXT, filler,
                                  sizeof filler) == 0);
  CHECK(x86_object_add_symbol(obj, "defined_fn", X86_SECTION_TEXT, 0, 8,
                              X86_SYMBOL_FUNCTION, X86_SYMBOL_GLOBAL,
                              &def_id) == 0);
  out_size = 0;
  CHECK(x86_assemble_helpers_at(obj, &m, 30, &out_size, &err) == 0);
  CHECK(err == NULL);
  CHECK(out_size == 32 + sizeof expected);
  temp_path(path, sizeof path, "at.o");
  CHECK(x86_object_write(obj, path) == 0);
  x86_object_free(obj);
  elf_read(path, &elf);
  text = find_section(&elf, ".text");
  CHECK(text >= 0);
  bytes = section_data(&elf, text, &len);
  CHECK(len == out_size);
  check_bytes(bytes + 32, sizeof expected, expected, sizeof expected);
  symtab = find_section(&elf, ".symtab");
  CHECK(symtab >= 0);
  s_at = find_sym(&elf, symtab, "__qcc_asm_at");
  CHECK(s_at > 0);
  CHECK(rd64(sym_entry(&elf, symtab, s_at) + 8) == 32);
  CHECK(rd64(sym_entry(&elf, symtab, s_at) + 16) == sizeof expected);
  /* The call binds to the pre-existing defined symbol, exactly once. */
  s_def = find_sym(&elf, symtab, "defined_fn");
  CHECK(s_def > 0);
  CHECK(count_syms(&elf, symtab, "defined_fn") == 1);
  CHECK(rd16(sym_entry(&elf, symtab, s_def) + 6) == (uint16_t)text);
  s_ext = find_sym(&elf, symtab, "ext_data");
  CHECK(s_ext > 0);
  CHECK(count_syms(&elf, symtab, "ext_data") == 1);
  rela = find_section(&elf, ".rela.text");
  CHECK(rela >= 0);
  rela_bytes = section_data(&elf, rela, &rela_len);
  CHECK(rela_len == 2 * 24);
  CHECK(rd64(rela_bytes + 0) == 33); /* 32 + rel32 field of the call */
  CHECK((int)(rd64(rela_bytes + 8) >> 32) == s_def);
  CHECK((uint32_t)(rd64(rela_bytes + 8) & 0xffffffffu) == 2);
  CHECK((int64_t)rd64(rela_bytes + 16) == -4);
  CHECK(rd64(rela_bytes + 24) == 40); /* 32 + disp32 field of the mov */
  CHECK((int)(rd64(rela_bytes + 32) >> 32) == s_ext);
  CHECK((uint32_t)(rd64(rela_bytes + 32) & 0xffffffffu) == 2);
  CHECK((int64_t)rd64(rela_bytes + 40) == -4);
  elf_free(&elf);
  remove(path);
}

static void expect_reject(const char *body, const char *needle) {
  IrModule m;
  IrAsmHelper h[1];
  X86Object *obj;
  const char *err = NULL;
  int rc;

  memset(h, 0, sizeof h);
  h[0].name = (char *)"__qcc_asm_bad";
  h[0].body = (char *)body;
  make_module(&m, h, 1);
  obj = x86_object_new(X86_OBJECT_ELF64);
  CHECK(obj != NULL);
  rc = x86_assemble_helpers(obj, &m, &err);
  CHECK(rc == -1);
  CHECK(err != NULL);
  CHECK(strstr(err, needle) != NULL);
  CHECK(strstr(err, "line ") != NULL);
  x86_object_free(obj);
}

static void test_rejections(void) {
  expect_reject("\tmovl $08, %eax\n", "invalid immediate");
  expect_reject("\tnop\n\tbogus %eax\n", "unsupported instruction");
  expect_reject("\tmovq %eax, %rbx\n", "width mismatch");
  expect_reject("\tmovq %foo, %rax\n", "invalid register");
  expect_reject("\t.bogus\n", "unsupported directive");
  expect_reject("\tjmp .Lmissing\n", "undefined local label");
  expect_reject("\tmovb %ah, %al\n", "high-byte registers");
  expect_reject("\tmovq %rax, %rbx %rcx\n", "line ");
  expect_reject("\taddq $1, (%rax,%rbx,3)\n", "memory scale");
  expect_reject("\tmovq (%rax,%rsp,4), %rax\n", "index register");
  expect_reject("\tmovq (%rax,,4), %rax\n", "scale requires an index");
  expect_reject("\tmovq (%rax\n", "invalid memory operand");
  expect_reject("\tmovq , %rax\n", "empty operand");
  expect_reject("\t1:\n", "invalid label name");
  expect_reject("\tmovq $sym+99999999999999, %rax\n", "invalid symbol addend");
  expect_reject("\tret %rax\n", "ret takes zero operands");
  expect_reject("\tje %rax\n", "requires a label or symbol target");
  expect_reject("\tcall *foo\n", "indirect call requires");
  expect_reject("\tnop %eax\n", "nop takes no operands");
  expect_reject("\tshlq (%rax)\n", "takes two operands");
  expect_reject("\t.globl a, b\n", "exactly one symbol");
  expect_reject("\t.local\n", "exactly one symbol");
  expect_reject("\t.type foo\n", ".type requires");
  expect_reject("\tfoo:\n\tfoo:\n", "duplicate label");
  expect_reject("\tmovq %rax, %rbx)\n", "operand");
  expect_reject("\tmovq $ext_sym, %rax)\n", "operand");
  expect_reject("\tmovq $a, $b, $c, $d\n", "too many operands");
  {
    /* 32-bit address registers are supported and encoded as their
       zero-extended 64-bit counterparts (no address-size prefix). */
    IrModule m;
    IrAsmHelper h[1];
    X86Object *obj;
    const char *err = NULL;
    memset(h, 0, sizeof h);
    h[0].name = (char *)"__qcc_asm_bad";
    h[0].body = (char *)"\tmovq (%edx), %rax\n";
    make_module(&m, h, 1);
    obj = x86_object_new(X86_OBJECT_ELF64);
    CHECK(x86_assemble_helpers(obj, &m, &err) == 0);
    x86_object_free(obj);
  }
  {
    IrModule m;
    IrAsmHelper h[2];
    X86Object *obj;
    const char *err = NULL;
    memset(h, 0, sizeof h);
    h[0].name = (char *)"dup";
    h[0].body = (char *)"\tnop\n";
    h[1].name = (char *)"dup";
    h[1].body = (char *)"\tnop\n";
    make_module(&m, h, 2);
    obj = x86_object_new(X86_OBJECT_ELF64);
    CHECK(x86_assemble_helpers(obj, &m, &err) == -1);
    CHECK(err != NULL && strstr(err, "duplicate inline asm helper name") != NULL);
    x86_object_free(obj);
  }
}

int main(void) {
  test_wrapper();
  test_extended_ops_and_relocs();
  test_no_label_and_coff();
  test_sse_ops();
  test_misc_encoding();
  test_helpers_at();
  test_rejections();
  printf("test_x86_asm: ok\n");
  return 0;
}
