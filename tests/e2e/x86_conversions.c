#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

int main(void) {
  int neg = -5;
  unsigned int u = 3;
  long l = -7;
  unsigned long ul = 9;
  int c = 0;

  printf("%u %ld %lu %u\n", neg + u, l + ul, (unsigned long)l, u - 5);
  printf("%d %d %ld %.1f\n", c ? -1 : 2u, c ? u : -1,
         c ? l : 2u, c ? 1.5 : 2.0);
  printf("%.2f %.2f\n", (double)(c ? 2 : 1.5),
         (double)(c ? 1.5f : 2));
  printf("%d %ld\n", (int)(c ? (long)-3 : (unsigned long)9),
         (long)(c ? (void *)0 : (void *)0));

  unsigned int x = 20;
  x += 3.9;
  x %= 6;
  x <<= 2;
  x >>= 1;
  int y = -20;
  y /= 3;
  y %= 4;
  y <<= 1;
  y >>= 1;
  unsigned int z = 1u;
  z -= 2u;
  printf("%u %d %u\n", x, y, z);

  int16_t s = -123;
  uint16_t us = 65500;
  int64_t i64 = -9000000000LL;
  uint64_t u64 = 18000000000000000000ULL;
  printf("%d %u %lld %llu %d\n", (int)s, (unsigned)us,
         (long long)i64, (unsigned long long)u64, (int)sizeof(bool));
  bool b = 42;
  printf("%d %d %d\n", b == 1, !b, b ? 10 : 20);
  return 0;
}
