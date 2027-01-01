#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qcc/unit.h"

static char path[] = "/tmp/qcc_test_parser_XXXXXX";
static char capture_path[] = "/tmp/qcc_test_parser_err_XXXXXX";

static void write_text(const char* text) {
  FILE* file = fopen(path, "wb");
  assert(file != NULL);
  assert(fwrite(text, 1, strlen(text), file) == strlen(text));
  assert(fclose(file) == 0);
}

static Unit* compile_text(const char* text, int expect_ok, char** diag) {
  Unit* unit = unit_create();
  Config config;
  int status;
  int saved = -1;

  assert(unit != NULL);
  memset(&config, 0, sizeof(config));
  unit_set_config(unit, &config);
  write_text(text);
  assert(unit_register(unit, path) == 0);

  if (!expect_ok) {
    fflush(stderr);
    saved = dup(fileno(stderr));
    assert(saved >= 0);
    assert(freopen(capture_path, "wb", stderr) == stderr);
  }
  status = unit_compile(unit);
  if (!expect_ok) {
    fflush(stderr);
    assert(dup2(saved, fileno(stderr)) == fileno(stderr));
    close(saved);
    FILE* capture = fopen(capture_path, "rb");
    assert(capture != NULL);
    assert(fseek(capture, 0, SEEK_END) == 0);
    long length = ftell(capture);
    assert(length >= 0);
    rewind(capture);
    char* out = malloc((size_t)length + 1);
    assert(out != NULL);
    if (length > 0)
      assert(fread(out, (size_t)length, 1, capture) == 1);
    out[length] = '\0';
    fclose(capture);
    *diag = out;
    assert(status > 0);
    assert(unit->tree == NULL);
  } else {
    assert(status == 0);
    assert(unit->tree != NULL);
  }
  return unit;
}

int main(void) {
  static const char valid[] =
    "int add(int a, int b) {\n"
    "  return a + b;\n"
    "}\n"
    "int main(void) {\n"
    "  int value = add(2, 3);\n"
    "  return value - 5;\n"
    "}\n";
  static const char invalid[] =
    "int main(void) {\n"
    "  return 1\n"
    "}\n";
  char* diagnostic = NULL;
  Unit* unit;
  Node* first;
  Node* second;
  int fd = mkstemp(path);
  int capture_fd = mkstemp(capture_path);

  assert(fd >= 0);
  assert(capture_fd >= 0);
  close(fd);
  close(capture_fd);

  unit = compile_text(valid, 1, NULL);
  assert(unit->tree->kind == NODE_TRANSLATION_UNIT);
  first = unit->tree->decl.body;
  assert(first != NULL && first->kind == NODE_FUNCTION);
  assert(first->decl.name != NULL &&
         strcmp(first->decl.name->spelling, "add") == 0);
  assert(first->decl.body != NULL && first->decl.body->kind == NODE_BLOCK);
  second = first->next;
  assert(second != NULL && second->kind == NODE_FUNCTION);
  assert(second->decl.name != NULL &&
         strcmp(second->decl.name->spelling, "main") == 0);
  assert(first->next->next == NULL);
  assert(unit_lower(unit) == 0);
  assert(unit->ir != NULL);
  unit_destroy(unit);

  unit = compile_text(invalid, 0, &diagnostic);
  assert(diagnostic != NULL);
  assert(strstr(diagnostic, path) != NULL);
  assert(strstr(diagnostic, ": error: ") != NULL);
  free(diagnostic);
  unit_destroy(unit);

  /* A missing ')' after a void parameter is a syntax error at the
     following token, not an unsupported-parameter diagnostic. */
  unit = compile_text("int main(void { return 0; }\n", 0, &diagnostic);
  assert(diagnostic != NULL);
  assert(strstr(diagnostic, "expected ')' before '{' token") != NULL);
  assert(strstr(diagnostic, "unsupported parameter type") == NULL);
  free(diagnostic);
  unit_destroy(unit);

  /* An unclosed block at EOF points back at the unmatched '{'. */
  unit = compile_text("int main(void){ if (1) { return 1;\n", 0, &diagnostic);
  assert(diagnostic != NULL);
  assert(strstr(diagnostic, "expected '}' before end of input") != NULL);
  assert(strstr(diagnostic, ": note:") != NULL);
  assert(strstr(diagnostic, "to match this") != NULL);
  free(diagnostic);
  unit_destroy(unit);

  /* Array parameters rewrite the parsed array type to a pointer; the
     discarded top array type and nested element array must both remain
     well-defined through semantics and destruction. */
  unit = compile_text(
    "void f1(char a1[4]);\n"
    "void f2(char a2[2][3]);\n"
    "void f3(char *a3[4]);\n"
    "void f4(char a4[]);\n",
    1, NULL);
  first = unit->tree->decl.body;
  assert(first != NULL && first->kind == NODE_PROTOTYPE);
  assert(first->next != NULL && first->next->kind == NODE_PROTOTYPE);
  assert(first->next->next != NULL && first->next->next->kind == NODE_PROTOTYPE);
  assert(first->next->next->next != NULL &&
         first->next->next->next->kind == NODE_PROTOTYPE);
  assert(first->next->next->next->next == NULL);
  unit_destroy(unit);

  /* Aggregate and _Atomic declarators share/own derived types; a pointer
     typedef used as the base of an abstract sizeof type-name must not be
     released by the parser after semantics adopts it. */
  unit = compile_text(
    "typedef int *ip;\n"
    "struct s { char m[4]; };\n"
    "_Atomic(int *) p;\n"
    "int x = sizeof(ip (*)[4]);\n",
    1, NULL);
  first = unit->tree->decl.body;
  assert(first != NULL &&
         (first->kind == NODE_OBJECT || first->kind == NODE_PROTOTYPE));
  unit_destroy(unit);

  /* Missing ')' after an abstract sizeof declarator must discard the
     pointer/array chain without leaking it. */
  unit = compile_text("int x = sizeof(int (*)[4];\n", 0, &diagnostic);
  assert(diagnostic != NULL);
  assert(strstr(diagnostic, "expected ')' before ';' token") != NULL);
  free(diagnostic);
  unit_destroy(unit);

  /* A syntax error after a typedef skips semantics entirely; the parser
     still has to release the pointer type it created for the typedef. */
  unit = compile_text("typedef int *ip;\nint main(void) { return 0; }\n"
                      "int broken = ;\n",
                      0, &diagnostic);
  assert(diagnostic != NULL);
  assert(strstr(diagnostic, ": error: ") != NULL);
  free(diagnostic);
  unit_destroy(unit);

  /* A repeated parser_run after a parse error must not free types the
     shared symtab still references (struct tag lookup on the second run). */
  unit = unit_create();
  {
    Config config;
    int saved;
    Node* first_run;
    Node* second_run;
    memset(&config, 0, sizeof(config));
    unit_set_config(unit, &config);
    write_text("struct s { int x; };\nint broken = ;\n");
    assert(unit_register(unit, path) == 0);
    assert(unit_preprocess(unit) == 0);
    assert(lexer_classify(unit->lexer) == 0);
    fflush(stderr);
    saved = dup(fileno(stderr));
    assert(saved >= 0);
    assert(freopen(capture_path, "wb", stderr) == stderr);
    first_run = parser_run(unit->parser);
    second_run = parser_run(unit->parser);
    fflush(stderr);
    assert(dup2(saved, fileno(stderr)) == fileno(stderr));
    close(saved);
    assert(first_run == NULL);
    assert(second_run == NULL);
  }
  unit_destroy(unit);

  unlink(path);
  unlink(capture_path);
  return 0;
}
