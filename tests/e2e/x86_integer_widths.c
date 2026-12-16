#include <stdio.h>

struct SmallLayout { char c; int i; char d; };
struct WideLayout { char c; long l; };

int main(void) {
  signed char sc = -5;
  unsigned char uc = 250;
  short ss = -1234;
  unsigned short us = 60000;
  int i = -100000;
  unsigned int ui = 3000000000u;
  long l = -9000000000L;
  unsigned long ul = 18000000000000000000UL;

  sc += 10;
  uc += 10;
  ss *= 3;
  us += 10000;
  printf("%d %d %d %u\n", (int)sc, (int)uc, (int)ss, (unsigned)us);
  printf("%d %u %ld %lu\n", i, ui, l, ul);
  printf("%d %u %ld %lu\n", i >> 3, ui >> 3, l >> 3, ul >> 3);
  printf("%d %u %ld %lu\n", i / 7, ui / 7, l / 7, ul / 7);
  printf("%d %u %ld %lu\n", i % 7, ui % 7, l % 7, ul % 7);
  printf("%d %d %d %d\n", i < -1, ui < 3000000001u,
         l < -1, ul < 18000000000000000001UL);
  printf("%ld %d %u %lu\n", (long)(unsigned int)i,
         (int)(unsigned long)ul, (unsigned int)l, (unsigned long)ui);

  {
    long a = 9000000000000L, b = 1234567L;
    unsigned long ua = 18000000000000000000UL, ub = 123456789UL;
    int x = 2000000000, y = 3;
    unsigned int ux = 4000000000u, uy = 7u;
    printf("%ld %ld %ld %ld\n", a * b, a / b, a % b, (long)(ua / ub));
    printf("%lu %lu %lu\n", ua * ub, ua / ub, ua % ub);
    printf("%d %d %u %u\n", x / y, x % y, ux / uy, ux % uy);
    printf("%d %u\n", x + y, ux * 3u);
    printf("%lx %lx %lx\n", (unsigned long)x << 33, ua >> 1,
           (unsigned long)-1 >> 1);
  }

  {
    _Bool b = 5;
    _Bool z = 0;
    int arr[4] = {1, 2, 3, 4};
    int *p = arr + 1;
    char c = 300;
    printf("%d %d %d %d %d\n", b, z, b + z,
           (int)(_Bool)256, (int)(_Bool)0.5);
    printf("%ld %ld %ld\n", (long)sizeof(struct SmallLayout),
           (long)sizeof(struct WideLayout), (long)sizeof(long));
    printf("%d %d %d %d\n", c, (int)(char)300,
           (int)(unsigned char)300, (int)(short)70000);
  }
  return 0;
}
