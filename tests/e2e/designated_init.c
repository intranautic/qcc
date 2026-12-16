#include <stdio.h>

struct Point {
  int x;
  int y;
  int z;
};

union Value {
  int i;
  char c;
};

int main(void) {
  struct Point p = {.y = 7, .x = 3};
  int values[5] = {[1] = 10, [4] = 40, [2] = 20};
  union Value v = {.c = 'Q'};
  printf("point: %d %d %d\n", p.x, p.y, p.z);
  for (int i = 0; i < 5; i++)
    printf("%d%s", values[i], i == 4 ? "\n" : " ");
  printf("union: %c %d\n", v.c, (int)sizeof(union Value));
  return 0;
}
