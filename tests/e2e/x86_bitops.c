#include <stdio.h>

static unsigned long shift_left64(unsigned long x, int s) {
  return x << s;
}

static unsigned long shift_right64(unsigned long x, int s) {
  return x >> s;
}

static long arithmetic_right64(long x, int s) {
  return x >> s;
}

static unsigned int shift_left32(unsigned int x, int s) {
  return x << s;
}

int main(void) {
  int s = 13;
  unsigned int u = 0xdeadbeefu;
  int si = -123456789;
  long l = -0x123456789abcL;
  unsigned long ul = 0xfedcba9876543210UL;

  printf("%u %u %u %u\n", u & (u >> 3), u | 0xf0f0f0f0u,
         u ^ 0x55555555u, ~u);
  printf("%u %u %d %d\n", shift_left32(u, s), shift_left32(u, 0),
         si >> 5, si << 3);
  printf("%lx %lx %lx %lx\n", shift_left64(ul, s), shift_right64(ul, s),
         (unsigned long)arithmetic_right64(l, s), ul >> 0);
  printf("%d %d\n", (int)(u << 31), (int)(si >> 31));
  printf("%u %d %d\n", u >> 31, (int)(l >> 63), (int)(ul >> 63));
  return 0;
}
