#include <stdio.h>

static int add_one(int x) {
  int out;
  __asm__("leal 1(%1), %0" : "=r"(out) : "r"(x));
  return out;
}

static int add_const(int x) {
  int out = x;
  __asm__("addl %1, %0" : "+r"(out) : "i"(5));
  return out;
}

static void inc_mem(int *p) {
  __asm__("incl %0" : "+m"(*p));
}

static int named(int a, int b) {
  int out;
  __asm__("leal (%[aa],%[bb]), %[res]"
          : [res] "=r"(out)
          : [aa] "r"(a), [bb] "r"(b));
  return out;
}

int main(void) {
  int v = 10;
  inc_mem(&v);
  printf("%d %d %d %d\n", add_one(4), add_const(7), v, named(3, 5));
  return 0;
}
