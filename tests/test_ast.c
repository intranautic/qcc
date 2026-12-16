#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qcc/ast.h"

static Node* node_new(int kind) {
  Node* node = calloc(1, sizeof(*node));
  assert(node != NULL);
  node->kind = kind;
  return node;
}

int main(void) {
  Node* root = node_new(NODE_TRANSLATION_UNIT);
  Node* first = node_new(NODE_FUNCTION);
  Node* second = node_new(NODE_FUNCTION);
  Node* body = node_new(NODE_BLOCK);
  Node* ret = node_new(NODE_RETURN);
  Node* value = node_new(NODE_CONST);
  Node* list[2];
  Token* first_name = token_create_pp(TOKEN_PP_IDENTIFIER, "first", 5);
  Token* second_name = token_create_pp(TOKEN_PP_IDENTIFIER, "second", 6);
  Token* zero = token_create_pp(TOKEN_PP_NUMBER, "0", 1);
  FILE* file;
  int saved;
  char buffer[1024];
  size_t count;

  assert(strcmp(ast_kindname(NODE_TRANSLATION_UNIT), "NODE_TRANSLATION_UNIT") == 0);
  assert(strcmp(ast_kindname(NODE_FUNCTION), "NODE_FUNCTION") == 0);
  assert(strcmp(ast_kindname(NODE_PROTOTYPE), "NODE_PROTOTYPE") == 0);
  assert(strcmp(ast_kindname(-1), "NODE_UNKNOWN") == 0);

  first->decl.name = first_name;
  second->decl.name = second_name;
  first->next = second;
  value->v.type = pred_int;
  value->v.value = zero;
  ret->c.cond = value;
  body->c.ifnode = ret;
  first->decl.body = body;
  root->decl.body = first;

  file = tmpfile();
  assert(file != NULL);
  fflush(stdout);
  saved = dup(fileno(stdout));
  assert(saved >= 0);
  assert(dup2(fileno(file), fileno(stdout)) == fileno(stdout));
  ast_dump(root, 0);
  fflush(stdout);
  assert(dup2(saved, fileno(stdout)) == fileno(stdout));
  close(saved);

  assert(fseek(file, 0, SEEK_END) == 0);
  assert(ftell(file) < (long)sizeof(buffer));
  rewind(file);
  count = fread(buffer, 1, sizeof(buffer) - 1, file);
  buffer[count] = '\0';
  fclose(file);

  assert(strstr(buffer, "NODE_TRANSLATION_UNIT\n") != NULL);
  assert(strstr(buffer, "  NODE_FUNCTION first\n") != NULL);
  assert(strstr(buffer, "  NODE_FUNCTION second\n") != NULL);
  assert(strstr(buffer, "    NODE_BLOCK\n") != NULL);
  assert(strstr(buffer, "      NODE_RETURN\n") != NULL);

  ast_fold(root);
  assert(root->kind == NODE_TRANSLATION_UNIT);
  ast_destroy(root);

  list[0] = node_new(NODE_CONST);
  list[1] = node_new(NODE_CONST);
  ast_destroy_all(list, 2);
  assert(list[0] == NULL && list[1] == NULL);

  ast_destroy(NULL);
  ast_destroy_all(NULL, 0);
  ast_fold(NULL);

  token_destroy(first_name);
  token_destroy(second_name);
  token_destroy(zero);
  return 0;
}
