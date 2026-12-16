#include <stdio.h>

typedef int (*binop)(int, int);

static int add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
static int apply(binop op, int a, int b) { return op(a, b); }

int main(void) {
  binop ops[2] = {add, mul};
  for (int i = 0; i < 2; i++)
    printf("%d\n", apply(ops[i], 3, 4));
  return 0;
}
