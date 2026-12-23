#include <stdio.h>

struct Pair {
  unsigned char narrow;
  long wide;
};

int main(void) {
  unsigned char c = 200;
  int i = 300;
  int value;

  c += i;
  printf("%u %d\n", (unsigned)c, (int)c);

  signed char sc = 100;
  sc += 100;
  printf("%d\n", (int)sc);

  unsigned char p = 255;
  value = ++p;
  printf("%d %u\n", value, (unsigned)p);

  signed char q = 127;
  value = ++q;
  printf("%d %d\n", value, (int)q);

  unsigned char d = 250;
  d -= 300;
  printf("%u\n", (unsigned)d);

  signed char s = 16;
  value = (s <<= 4);
  printf("%d %d\n", value, (int)s);

  unsigned int ui = 4000000000u;
  ui += 1000000000u;
  printf("%u\n", (unsigned)ui);

  long l = 1000;
  sc = -10;
  sc += l;
  printf("%d\n", (int)sc);

  struct Pair pair = {250, 500};
  pair.narrow += pair.wide;
  printf("%u %ld\n", (unsigned)pair.narrow, pair.wide);

  return 0;
}
