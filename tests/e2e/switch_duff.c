#include <stdio.h>

static void set_dwords(unsigned int *p, unsigned int val, int dwords) {
  size_t n;
  if (dwords == 0)
    return;
  n = (size_t)(dwords + 3) / 4;
  switch (dwords % 4) {
  default:
  case 0:
    do {
      *p++ = val;
    case 3:
      *p++ = val;
    case 2:
      *p++ = val;
    case 1:
      *p++ = val;
    } while (--n);
  }
}

int main(void) {
  for (int dwords = 0; dwords <= 8; dwords++) {
    unsigned int buf[12];
    for (int i = 0; i < 12; i++)
      buf[i] = 0xdeadbeefu;
    set_dwords(buf, (unsigned int)(dwords * 10), dwords);
    printf("%d:", dwords);
    for (int i = 0; i < 10; i++)
      printf(" %x", buf[i]);
    printf("\n");
  }
  return 0;
}
