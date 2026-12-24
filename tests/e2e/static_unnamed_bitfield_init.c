struct Inner {
  int x;
  int y;
};

struct Outer {
  unsigned flag : 3;
  unsigned : 0;
  struct Inner inner;
  int tail;
};

struct Bits {
  unsigned a : 3;
  unsigned b : 5;
  unsigned c : 4;
};

static struct Outer g = {1, {2, 3}, 4};
static struct Bits bits = {5, 17, 9};
static struct Bits dbits = {.b = 17, .a = 5, .c = 9};

int main(void) {
  struct Outer local = {5, {6, 7}, 8};
  struct Bits local_bits = {5, 17, 9};
  struct Bits local_dbits = {.b = 17, .a = 5, .c = 9};
  const unsigned char *p;
  if (sizeof(struct Outer) != 16 || sizeof(struct Bits) != 4)
    return 1;
  if (g.inner.x != 2 || g.inner.y != 3 || g.tail != 4)
    return 2;
  if (local.inner.x != 6 || local.inner.y != 7 || local.tail != 8)
    return 3;
  if (g.flag != 1 || local.flag != 5)
    return 4;
  p = (const unsigned char *)&bits;
  if (p[0] != 0x8d || p[1] != 0x09)
    return 5;
  p = (const unsigned char *)&dbits;
  if (p[0] != 0x8d || p[1] != 0x09)
    return 6;
  p = (const unsigned char *)&local_bits;
  if (p[0] != 0x8d || p[1] != 0x09)
    return 7;
  p = (const unsigned char *)&local_dbits;
  if (p[0] != 0x8d || p[1] != 0x09)
    return 8;
  return 0;
}
