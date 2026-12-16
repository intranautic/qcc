#include <stdio.h>

struct Frame {
  char pad[56];
  int tail;
};

typedef int check_layout[
  sizeof(struct Frame) == sizeof(((struct Frame *)0)->pad) + sizeof(int) ? 1 : -1
];

__attribute__((unused)) static int __attribute__((noinline)) helper(int x) {
  return x + 1;
}

static int __attribute__((unused)) helper2(int x) {
  return x * 2;
}

int main(void) {
  int x = 4;
  __asm__ __volatile__("nop" : "+r"(x) :: "memory");
  __asm__("nop");
  printf("%d %d %d\n", helper(x), helper2(x), (int)sizeof(check_layout));
  return 0;
}
