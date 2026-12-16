#include <stdio.h>
#include "shared.h"
int main(void) {
  char buf[64];
  int n = format_value(buf, sizeof buf, "%.2f:%d:%s", 3.25, 42, "ok");
  printf("%s %d %.2f\n", buf, n, sum_many(3, 1.25, 2.5, 4.75));
  printf("%.2f\n", sum_many(9, 1.,2.,3.,4.,5.,6.,7.,8.,9.));
  return 0;
}
