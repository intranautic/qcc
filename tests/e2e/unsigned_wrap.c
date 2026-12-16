#include <stdio.h>
#include <limits.h>

static unsigned int step(unsigned int x, int n) {
  for (int i = 0; i < n; i++)
    x = x * 1103515245u + 12345u;
  return x;
}

int main(void) {
  unsigned int max = UINT_MAX;
  unsigned int wrapped = max + 1u;
  unsigned int shifted = max >> 4;
  signed char sc = (signed char)200;
  unsigned char uc = (unsigned char)200;
  printf("%u %u %u %u\n", max, wrapped, shifted, step(7u, 3));
  printf("%d %u %d %d\n", sc, uc, -7 / 2, -7 % 2);
  printf("%d\n", (int)(unsigned char)-1);
  return 0;
}
