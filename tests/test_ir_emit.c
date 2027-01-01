#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qcc/ir_emit.h"
#include "qcc/regalloc.h"
#include "qcc/unit.h"

static char path[] = "/tmp/qcc_test_ir_emit_XXXXXX";

static char* emit_text(const char* text) {
  Unit* unit = unit_create();
  Config config;
  FILE* file;
  FILE* out;
  char* buffer = NULL;
  size_t length = 0;

  assert(unit != NULL);
  memset(&config, 0, sizeof(config));
  unit_set_config(unit, &config);
  file = fopen(path, "wb");
  assert(file != NULL);
  assert(fwrite(text, 1, strlen(text), file) == strlen(text));
  assert(fclose(file) == 0);
  assert(unit_register(unit, path) == 0);
  assert(unit_compile(unit) == 0);
  assert(unit->tree != NULL);
  assert(unit_lower(unit) == 0);
  assert(unit->ir != NULL);

  out = open_memstream(&buffer, &length);
  assert(out != NULL);
  RegAllocPlacement *placement = NULL;
  assert(regalloc_finalize(unit->ir, &placement) == 0);
  assert(placement != NULL);
  assert(ir_emit_qbe(unit->ir, placement, out) == 0);
  regalloc_placement_free(placement);
  assert(fclose(out) == 0);
  assert(buffer != NULL && length > 0);
  unit_destroy(unit);
  return buffer;
}

int main(void) {
  int fd = mkstemp(path);
  char* il;
  assert(fd >= 0);
  close(fd);

  il = emit_text(
    "extern int printf(const char *, ...);\n"
    "int table[3] = {1, 2, 3};\n"
    "static int helper(short a, unsigned char b) {\n"
    "  int x = a / b;\n"
    "  unsigned int y = (unsigned int)a;\n"
    "  return (int)(y % 7u) + (int)((long)x >> 3);\n"
    "}\n"
    "int byte_round(unsigned char *p) {\n"
    "  *p = 250;\n"
    "  return *p;\n"
    "}\n"
    "double scale(double x) { return x * 2.0 + 1.0 / x; }\n"
    "int less(double a, double b) { return a < b; }\n"
    "unsigned int udivmod(unsigned int a, unsigned int b) {\n"
    "  return a / b + a % b;\n"
    "}\n"
    "long lshift(long a, long b) {\n"
    "  return (a << (b & 63)) + (a >> (b & 63));\n"
    "}\n"
    "int main(void) {\n"
    "  double d = helper(-4, 2);\n"
    "  printf(\"%.1f\\n\", d);\n"
    "  return table[1] + byte_round((unsigned char *)table) +\n"
    "    less(scale(2.5), 8.0) + (int)udivmod(9, 4) + (int)lshift(16, 2);\n"
    "}\n");

  /* x86-64 codegen lowering details visible in QBE IL. */
  assert(strstr(il, "export data $table =") != NULL);
  /* The static single-use helper is inlined into main and pruned. */
  assert(strstr(il, "function w $helper(") == NULL);
  assert(strstr(il, "function w $main(") != NULL);
  assert(strstr(il, "export function w $byte_round(") != NULL);
  assert(strstr(il, "storeh ") != NULL);
  assert(strstr(il, "storeb 250, ") != NULL);
  assert(strstr(il, "loadsh ") != NULL);
  assert(strstr(il, "loadub ") != NULL);
  assert(strstr(il, " =w div ") != NULL);
  assert(strstr(il, " =w urem ") != NULL);
  assert(strstr(il, "extsw ") != NULL);
  assert(strstr(il, " =d mul ") != NULL);
  assert(strstr(il, " =d div ") != NULL);
  assert(strstr(il, " =w cltd ") != NULL);
  assert(strstr(il, " =w udiv ") != NULL);
  assert(strstr(il, " =w urem ") != NULL);
  assert(strstr(il, " =l shl ") != NULL);
  assert(strstr(il, " =l sar ") != NULL);
  /* Variadic calls must carry the QBE `...` marker so the backend
     materializes the x86-64 SSE register count in %al. */
  assert(strstr(il, "call $printf(l $.") != NULL);
  assert(strstr(il, ", ..., d ") != NULL);
  free(il);

  il = emit_text(
    "typedef __builtin_va_list va_list;\n"
    "typedef int (*vf)(const char *, ...);\n"
    "extern int printf(const char *, ...);\n"
    "long va_sum(int n, ...) {\n"
    "  va_list ap;\n"
    "  long total = 0;\n"
    "  __builtin_va_start(ap, n);\n"
    "  for (int i = 0; i < n; i++)\n"
    "    total += __builtin_va_arg(ap, int);\n"
    "  __builtin_va_end(ap);\n"
    "  return total;\n"
    "}\n"
    "int forward(vf f) { return f(\"%d\", 7); }\n"
    "int main(void) {\n"
    "  printf(\"%ld\\n\", va_sum(2, 3, 4));\n"
    "  return forward(printf);\n"
    "}\n");

  assert(strstr(il, "export function l $va_sum(w %") != NULL);
  assert(strstr(il, "vastart ") != NULL);
  assert(strstr(il, " =w vaarg ") != NULL);
  assert(strstr(il, "call $va_sum(w 2, ..., w 3, w 4)") != NULL);
  assert(strstr(il, " =w call %") != NULL);
  assert(strstr(il, ", ..., w 7)") != NULL);
  assert(strstr(il, "call $forward(l $printf)") != NULL);
  free(il);

  il = emit_text(
    "_Thread_local int tls_counter = 3;\n"
    "_Atomic int atomic_counter;\n"
    "int use_tls(int delta) {\n"
    "  tls_counter += delta;\n"
    "  atomic_counter += 2;\n"
    "  return tls_counter + atomic_counter;\n"
    "}\n");

  assert(strstr(il, "export thread data $tls_counter =") != NULL);
  assert(strstr(il, "thread $tls_counter") != NULL);
  assert(strstr(il, "call $__atomic_fetch_add_4(") != NULL);
  assert(strstr(il, "call $__atomic_load_4(") != NULL);
  free(il);

  /* Local stack-slot addresses used as values must be marked escaped in
     the QBE IL so backend slot coalescing does not assert on phi uses. */
  il = emit_text(
    "int carry(int n) {\n"
    "  int x = 5;\n"
    "  int *p = 0;\n"
    "  int i;\n"
    "  for (i = 0; i < n; i++)\n"
    "    p = &x;\n"
    "  return p != 0;\n"
    "}\n");
  assert(strstr(il, " =l sub %") != NULL);
  free(il);

  unlink(path);
  return 0;
}
