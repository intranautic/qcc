#include <stdio.h>
struct S { long x; int y; };
union U { long x; int y; };
static int calls;
static int bump(void) {
  calls++;
  return calls;
}
int main(void) {
  struct S s = { 11, 22 };
  union U u = { 7 };
  struct S s2 = (bump(), s);
  union U u2 = ((bump(), u));
  struct S s3;
  union U u3;
  s3 = (bump(), s2);
  u3 = ((bump(), u2));
  printf("%ld %d %ld %ld %d %ld %d\n",
         s2.x, s2.y, u2.x, s3.x, s3.y, u3.x, calls);
  return !(s2.x == 11 && s2.y == 22 && u2.x == 7 &&
           s3.x == 11 && s3.y == 22 && u3.x == 7 && calls == 4);
}
