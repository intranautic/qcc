#include <stdio.h>
struct Pair { int a; long b; };
extern int shared;
extern int tentative;
int bump(int x);
int get_hidden(void);
struct Pair make_pair(int a, long b);
long use_pair(struct Pair p);
extern int (*op_fn)(int);
static int helper(int x) { return x - 1; }
int main(void) {
  int r = bump(4) + helper(7) + get_hidden();
  struct Pair p = make_pair(6, 9L);
  printf("%d %d %d %ld %ld %d\n", shared, tentative, get_hidden(), p.a, use_pair(p), op_fn(2));
  return r == 30 ? 0 : 1;
}
