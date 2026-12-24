#include <stdio.h>
static int global_i[4] = { 10, 20, 30, 40 };
static unsigned int global_u = 7;
static int take_int(int *p) { return *p; }
static int *to_signed(unsigned int *p) { return p; }
int main(void) {
  int *ip = &global_i[0];
  char *cp = (char *)&global_i[1];
  long *lp = (long *)&global_i[2];
  unsigned int *up = (unsigned int *)ip;
  void *vp = ip;
  int *nullp = 0;
  int *signed_from_unsigned = to_signed(&global_u);
  unsigned int *unsigned_from_signed = ip;
  int eq = (ip == cp) + (ip == lp) + (ip == up);
  int ne = (ip != cp) + (ip != lp) + (ip != up);
  int rel = (ip < cp) + (cp < lp) + (ip > cp) + (ip >= cp) +
            (lp > cp) + (lp <= lp);
  int null_void = (nullp == 0) + (nullp != 0) + (ip == vp) +
                  (ip != vp) + (vp == 0) + (vp != 0) + (ip < vp) +
                  (ip <= vp) + (ip > vp) + (ip >= vp) +
                  (ip >= 0) + (0 < ip);
  int sign = (ip == up) + (ip != up) + (ip < up) + (ip <= up) +
             (ip > up) + (ip >= up);
  int alias = take_int(&global_u) + take_int(unsigned_from_signed) +
              *signed_from_unsigned;
  printf("%d %d %d %d %d %d\n", eq, ne, rel, null_void, sign, alias);
  return !(eq == 1 && ne == 2 && rel == 4 && null_void == 7 &&
           sign == 3 && alias == 24);
}
