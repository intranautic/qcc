#include <stdio.h>
#include <stdarg.h>

static long mix(int n, ...) {
  va_list ap, cp;
  long total = 0;
  va_start(ap, n);
  va_copy(cp, ap);
  for (int i = 0; i < n; i++) {
    int kind = va_arg(ap, int);
    if (kind == 0)
      total += va_arg(ap, int);
    else if (kind == 1)
      total += (long)va_arg(ap, double);
    else if (kind == 2)
      total += va_arg(ap, long);
    else {
      const char *s = va_arg(ap, const char *);
      total += s[0];
    }
  }
  for (int i = 0; i < 4; i++)
    total += va_arg(cp, int);
  va_end(cp);
  va_end(ap);
  return total;
}

static double many(int n, ...) {
  va_list ap;
  double total = 0;
  va_start(ap, n);
  for (int i = 0; i < n; i++)
    total += va_arg(ap, double);
  va_end(ap);
  return total;
}

int main(void) {
  printf("%ld %.1f\n",
         mix(5, 0, 7, 1, 2.5, 1, 3.5, 2, 100L, 3, "A", 10, 20, 30, 40),
         many(10, 1., 2., 3., 4., 5., 6., 7., 8., 9., 10.));
  return 0;
}
