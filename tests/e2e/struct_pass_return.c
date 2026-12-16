#include <stdio.h>

struct Vec2 {
  long x;
  int y;
};

struct Vec2 add_scaled(struct Vec2 a, struct Vec2 b, int scale) {
  struct Vec2 result;
  result.x = a.x + b.x * scale;
  result.y = a.y + b.y * scale;
  return result;
}

int main(void) {
  struct Vec2 a = {2, -3};
  struct Vec2 b = {5, 7};
  struct Vec2 copy = a;
  struct Vec2 result = add_scaled(copy, b, 4);
  printf("%ld %d\n", result.x, result.y);
  return 0;
}
