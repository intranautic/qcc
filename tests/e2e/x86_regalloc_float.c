#include <stdio.h>

static double mix(int n) {
  double a = 1.0, b = 2.0, c = 3.0, d = 4.0, e = 5.0;
  long p = 10, q = 20, r = 30, s = 40;
  for (int i = 0; i < n; i++) {
    double t = a + b * (i + 1);
    long u = p + q + i;
    a = b;
    b = c;
    c = d;
    d = e;
    e = t;
    p = q;
    q = r;
    r = s;
    s = u;
    if ((i & 3) == 0) {
      t = a - c;
      u = p ^ r;
    }
    a += t * 0.5;
    p += u & 7;
  }
  return a + b + c + d + e + (double)(p + q + r + s);
}

int main(void) {
  double total = 0;
  for (int i = 1; i <= 8; i++)
    total += mix(i);
  printf("%.3f\n", total);
  return 0;
}
