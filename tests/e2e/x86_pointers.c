#include <stdio.h>

typedef int (*fn_t)(int);

static int twice(int x) { return x * 2; }
static int inc(int x) { return x + 1; }

static int sum(const int *p, int n) {
  int s = 0;
  for (int i = 0; i < n; i++)
    s += p[i];
  return s;
}

int main(void) {
  int a[5] = {10, 20, 30, 40, 50};
  int *p = a + 2;
  int *q = 2 + a;
  int *r;
  r = a;
  printf("%d %d %ld %ld %d\n", *p, *q,
         (long)(q - a), (long)(a + 4 - p), (int)(r == a));
  printf("%d %d %d %d\n", a == p, a != p, p == q, p != q);
  printf("%d %d\n", sum(a + 1, 3), sum(&a[2], 2));
  printf("%d %d\n", p[-1], *(a + 3));

  fn_t f = twice;
  printf("%d\n", f(7));
  f = inc;
  printf("%d\n", f(7));

  {
    int values[3] = {1, 2, 3};
    int *vp = 0;
    vp = values;
    char s[] = "abc";
    const char *t = s;
    printf("%d %d %s %c\n", vp[1], *(values + 2), t, t[1]);
  }
  return 0;
}
