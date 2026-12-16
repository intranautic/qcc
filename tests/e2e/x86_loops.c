#include <stdio.h>

static int side = 0;

static int trace(int x) {
  side += x;
  return x;
}

int main(void) {
  int a[12];
  for (int i = 0; i < 12; i++)
    a[i] = (i * 7 + 3) % 11 - 5;
  int total = 0;
  for (int i = 0; i < 12; i++)
    if (a[i] > 0)
      total += a[i] * (i + 1);
  for (int i = 0; i < 12; i++) {
    if (a[i] == 0)
      continue;
    if (a[i] < -3)
      break;
    total -= a[i];
  }
  int n = 0;
  for (int i = 0; i < 12;) {
    a[i] += n;
    i += 2;
    n++;
  }
  int p[8] = {0};
  int *q = p;
  for (int i = 0; i < 8; i++)
    p[i] = i + 1;
  for (int i = 0; i < 8; i++) {
    q[i] ^= (i & 3);
    if (i == 3) {
      int v = trace(q[i]);
      side += v;
    }
  }
  double sum = 0;
  for (double d = 0.0; d < 3.0; d += 0.5)
    sum += d;
  for (unsigned u = 10; u > 5; u--)
    total += (int)u;
  printf("%d %d %d %.2f %d\n", total, a[5], side, sum, p[7]);
  return 0;
}
