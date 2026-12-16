#include <stdio.h>

struct Inner {
  char tag[3];
  int vals[3];
};

union U {
  double d;
  long l;
  char bytes[8];
};

struct Outer {
  union U u;
  struct Inner in;
  int tail;
};

static struct Outer g = {
  .u = { .l = 0x0102030405060708L },
  .in = { "ab", {4, 5, 6} },
  .tail = 9
};

static struct Inner make_inner(int base) {
  struct Inner x = { "xy", {base, base + 1, base + 2} };
  return x;
}

static int take(struct Inner in, int i) {
  return in.vals[i] + in.tag[0];
}

struct Point {
  int x;
  int y;
};

typedef struct Point (*point_fn)(struct Point, int);

static struct Point shift_point(struct Point p, int delta) {
  p.x += delta;
  p.y += delta;
  return p;
}

int main(void) {
  struct Outer o = g;
  struct Outer z = {0};
  struct Inner a = make_inner(10);
  struct Inner b = a;
  union U u;
  u.l = 0x1122334455667788L;

  printf("%d %d %d %d\n", (int)o.in.tag[0], o.in.vals[1],
         o.tail, z.tail);
  printf("%d %ld %d %d\n", take(a, 2), b.vals[0],
         (int)u.bytes[0], (int)u.bytes[7]);

  struct Outer copies[2] = {o, z};
  copies[1] = copies[0];
  copies[1].in.vals[2] = 99;
  printf("%d %d %ld\n", copies[0].in.vals[2], copies[1].in.vals[2],
         (long)sizeof(struct Outer));

  /* Scalar initializer through brace elision, and local unions copied into
     a designated aggregate member. */
  union U local = u;
  struct Outer pair = { .u = local, .in = make_inner(20), .tail = 3 };
  printf("%ld %d %d %d\n", pair.u.l, pair.tail,
         pair.in.vals[1], take(pair.in, 0));

  struct Point p = (struct Point){ .y = 4, .x = 3 };
  int (*row)[3] = &(int[3]){7, 8, 9};
  printf("%d %d %d %d %d\n", p.x, p.y, row[0][0],
         row[0][2], (*row)[1]);
  point_fn pf = shift_point;
  struct Point shifted = pf(p, 5);
  printf("%d %d\n", shifted.x, shifted.y);
  return 0;
}
