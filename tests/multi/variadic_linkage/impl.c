#include <stdarg.h>
#include <stdio.h>
#include "shared.h"
int format_value(char *out, unsigned long n, const char *fmt, ...) {
  va_list ap;
  int result;
  va_start(ap, fmt);
  result = vsnprintf(out, n, fmt, ap);
  va_end(ap);
  return result;
}
double sum_many(int n, ...) {
  va_list ap;
  double total = 0;
  va_start(ap, n);
  for (int i = 0; i < n; i++) total += va_arg(ap, double);
  va_end(ap);
  return total;
}
