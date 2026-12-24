#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qcc/unit.h"

static char path[] = "/tmp/qcc_test_semantics_XXXXXX";

static void write_text(const char* text) {
  FILE* file = fopen(path, "wb");
  assert(file != NULL);
  assert(fwrite(text, 1, strlen(text), file) == strlen(text));
  assert(fclose(file) == 0);
}

static Unit* compile_text(const char* text) {
  Unit* unit = unit_create();
  Config config;

  assert(unit != NULL);
  memset(&config, 0, sizeof(config));
  unit_set_config(unit, &config);
  write_text(text);
  assert(unit_register(unit, path) == 0);
  assert(unit_compile(unit) == 0);
  assert(unit->tree != NULL);
  return unit;
}

int main(void) {
  static const char source[] =
    "int f(int a, long b) {\n"
    "  unsigned char c = a;\n"
    "  c += b;\n"
    "  if (c) c++;\n"
    "  return c;\n"
    "}\n";
  int fd = mkstemp(path);
  Unit* unit;
  Node* fn;
  Node* body;
  Node* stmt;
  Node* cond;
  Node* init;
  Type* char_type;
  int saw_init = 0, saw_assign = 0, saw_if = 0, saw_return = 0;

  assert(fd >= 0);
  close(fd);

  unit = compile_text(source);
  fn = unit->tree->decl.body;
  assert(fn && fn->kind == NODE_FUNCTION);
  body = fn->decl.body;
  assert(body && body->kind == NODE_BLOCK);

  for (stmt = body->c.ifnode; stmt; stmt = stmt->next) {
    if (stmt->kind == NODE_EXPR && stmt->c.cond &&
        stmt->c.cond->kind == NODE_ASSIGN) {
      Node* assign = stmt->c.cond;
      if (assign->sem_op && strcmp(assign->sem_op, "add_assign") == 0) {
        assert(assign->op_type == pred_long);
        assert(assign->e.rhs->conv_kind == SEM_CONV_VALUE);
        assert(assign->e.rhs->conv_type == pred_long);
        saw_assign = 1;
      }
    } else if (stmt->kind == NODE_EXPR && stmt->c.cond &&
               stmt->c.cond->kind == NODE_POSTFIX) {
      assert(stmt->c.cond->op_type == pred_int);
    } else if (stmt->kind == NODE_IF) {
      cond = stmt->c.cond;
      assert(cond && cond->conv_kind == SEM_CONV_TRUTH);
      assert(cond->conv_type == pred_int);
      saw_if = 1;
    } else if (stmt->kind == NODE_RETURN) {
      cond = stmt->c.cond;
      assert(cond && cond->conv_kind == SEM_CONV_VALUE);
      assert(cond->conv_type == pred_int);
      saw_return = 1;
    } else if (stmt->kind == NODE_OBJECT) {
      init = stmt->decl.init;
      assert(init && init->conv_kind == SEM_CONV_VALUE);
      char_type = stmt->type;
      assert(char_type && char_type->size == 1 && type_isunsign(char_type));
      assert(init->conv_type == char_type);
      saw_init = 1;
    }
  }
  assert(saw_init && saw_assign && saw_if && saw_return);

  /* Lowering consumes the annotations and must not need to infer them. */
  assert(unit_lower(unit) == 0);
  assert(unit->ir != NULL);

  unit_destroy(unit);
  /* Aggregate comma results are valid C values and lower without a scalar
     conversion annotation on the right operand. */
  {
    static const char agg[] =
      "struct S { long x; int y; };\n"
      "union U { long x; int y; };\n"
      "int f(void) { return 1; }\n"
      "int g(void) {\n"
      "  struct S s = { 1, 2 };\n"
      "  union U u = { 3 };\n"
      "  struct S s2 = (f(), s);\n"
      "  union U u2 = ((f(), u));\n"
      "  s2 = (f(), s);\n"
      "  u2 = (f(), u);\n"
      "  return (int)(s2.x + u2.x);\n"
      "}\n";
    Unit* agg_unit = compile_text(agg);
    assert(unit_lower(agg_unit) == 0);
    assert(agg_unit->ir != NULL);
    unit_destroy(agg_unit);
  }
  unlink(path);
  return 0;
}
