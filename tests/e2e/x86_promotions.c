#include <stdio.h>

int main(void) {
  unsigned char uc = 200;
  signed char sc = -100;
  unsigned short us = 65000;
  short ss = -30000;
  unsigned int ui = 7;
  int c = 1;

  printf("%d %d %d %d\n", ~uc, ~sc, ~us, ~ss);
  printf("%d %d %u %u\n", uc << 2, sc >> 2, us * 2u, (unsigned)ss >> 1);
  printf("%d %d\n", (int)sizeof(uc + uc), (int)sizeof(+uc));
  printf("%d %d %d %d\n", uc > sc, us > ss, (int)uc == 200, (int)ss < 0);
  printf("%d %d %.1f %d %d\n", c ? -1 : 2u, c ? -1 : 2,
         c ? 1.5 : 2.0, (int)(c ? (double)ui : -1.0),
         (int)(c ? 1 : 2.9));
  int x = 100;
  x += 2.7;
  long l = 20;
  l /= 3;
  uc += 100;
  printf("%d %ld %d\n", x, l, (int)uc);
  return 0;
}
