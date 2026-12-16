#include <stdio.h>

static int add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
typedef int (*op)(int, int);

struct Pair {
  int kind;
  const char *name;
  op fn;
};

static const char greeting[] = "hello";

struct Pair table[] = {
  {1, greeting, add},
  {2, "world", mul},
  {.kind = 3, .name = "zero"}
};

int partial[8] = {1, 6};
static struct {
  int a[3];
  long b;
} nested = {{7, 8, 9}, 10};

static int counter(void) {
  static int n = 5;
  return n++;
}

int main(void) {
  int sum = 0;
  for (unsigned i = 0; i < sizeof table / sizeof table[0]; i++)
    printf("%d %s %d\n", table[i].kind, table[i].name,
           table[i].fn ? table[i].fn(i + 2, 3) : -1);
  for (int i = 0; i < 8; i++)
    sum += partial[i];
  {
    int first = counter();
    int second = counter();
    printf("%d %d %d %d %d\n", sum, nested.a[1], (int)nested.b,
           first, second);
  }
  return 0;
}
