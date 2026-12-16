#include <stdio.h>
#include <stdarg.h>

typedef int (*printf_fn)(const char *, ...);
typedef double (*mixed_fn)(int, double, long, double, int, double, int, double);

static long ten_args(long a, long b, long c, long d, long e,
                     long f, long g, long h, long i, long j) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e +
    6 * f + 7 * g + 8 * h + 9 * i + 10 * j;
}

static double nine_doubles(double a, double b, double c, double d, double e,
                           double f, double g, double h, double i) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e +
    6 * f + 7 * g + 8 * h + 9 * i;
}

static double mixed_args(int a, double b, long c, double d,
                         int e, double f, int g, double h) {
  return a + b + c + d + e + f + g + h;
}

static double call_mixed(mixed_fn fn, int first) {
  return fn(first, 2.5, 3, 4.5, 5, 6.5, 7, 8.5);
}

static int indirect_printf(const char *fmt, ...) {
  va_list ap;
  int result;
  va_start(ap, fmt);
  result = vprintf(fmt, ap);
  va_end(ap);
  return result;
}

int main(void) {
  printf_fn p = printf;
  printf("%ld\n", ten_args(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
  printf("%.2f\n", nine_doubles(1, 2, 3, 4, 5, 6, 7, 8, 9));
  printf("%.2f\n", mixed_args(1, 2.5, 3, 4.5, 5, 6.5, 7, 8.5));
  printf("%.2f\n", call_mixed(mixed_args, 1));
  p("%.1f %d\n", 1.5, 2);
  indirect_printf("%s %ld\n", "indirect", 9L);
  return 0;
}
