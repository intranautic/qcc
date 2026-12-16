#include <stdio.h>

static int classify(int x) {
  int r = 0;
  switch (x) {
    case -2:
      r += 1;
    case 0:
      r += 2;
      break;
    case 3:
      r = 30;
      break;
    default:
      r = -1;
      break;
    case 100:
      r = 100;
  }
  return r;
}

static int long_switch(long x) {
  switch (x) {
    case -9000000000L: return 1;
    case -3: return 2;
    case 5: return 3;
    case 1000000: return 4;
    default: return 0;
  }
}

int main(void) {
  for (int i = 0; i < 110; i++)
    if (i == 1 || i == 2 || i == 4)
      printf("%d:%d ", i, classify(i));
  printf("\n");

  int x = 0;
  goto skip;
  x = 99;
skip:
  for (int i = 0; i < 5; i++) {
    if (i == 2)
      continue;
    x += i;
  }
  int y = 0;
  do {
    y++;
    if (y == 3)
      break;
  } while (y < 10);
  int a = 1, b = 2;
  int c = (a++, b += 3, a + b);
  printf("%d %d %d %d %d\n", x, y, a, b, c);
  long values[] = {-9000000000L, -3, 5, 1000000, 7};
  for (int i = 0; i < 5; i++)
    printf("%d", long_switch(values[i]));
  printf("\n");
  return 0;
}
