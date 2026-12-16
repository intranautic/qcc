#include <stdarg.h>
#include <stdio.h>

static double sum_doubles(int n, ...) {
  va_list ap, copy;
  double total = 0;
  va_start(ap, n);
  va_copy(copy, ap);
  for (int i = 0; i < n; i++)
    total += va_arg(ap, double);
  for (int i = 0; i < n; i++)
    total += va_arg(copy, double);
  va_end(copy);
  va_end(ap);
  return total;
}

static float nine_floats(float a, float b, float c, float d, float e,
                         float f, float g, float h, float i) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e +
    6 * f + 7 * g + 8 * h + 9 * i;
}

static double mixed_float_args(int a, float b, double c, long d,
                               float e, double f, float g, double h,
                               int i, float j) {
  return (double)a + b + c + (double)d + e + f + g + h + i + j;
}

int main(void) {
  float f = -1.25f;
  double d = 3.75;
  double big = (double)4000000000u;
  unsigned long u64 = 18000000000000000000UL;
  double du = (double)u64;
  printf("%.2f %.2f %.2f %.2f\n", (double)f, (double)(int)d,
         (double)(unsigned int)d, big);
  printf("%d %u %ld %lu\n", (int)(f * 2), (unsigned int)(d * 2),
         (long)(-d * 4), (unsigned long)du);
  printf("%.2f %.2f\n", sum_doubles(2, 1.5, 2.5),
         sum_doubles(9, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0));
  printf("%d %d %d %d\n", d > f, d < f, f != 0.0f, !(d == 3.75));
  printf("%.3f\n", (double)(float)1.0 / 3.0f);
  printf("%.2f %.2f\n", (double)nine_floats(1, 2, 3, 4, 5, 6, 7, 8, 9),
         mixed_float_args(1, 2.5f, 3.5, 4, 5.5f, 6.5, 7.5f, 8.5, 9, 10.5f));
  return 0;
}
