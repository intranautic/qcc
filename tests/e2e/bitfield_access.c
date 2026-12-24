/* Bit-field member reads/writes must extract and insert only the field's
 * bits, preserving adjacent members that share the same storage unit. */
struct Mixed {
  unsigned int tnum;
  unsigned char iDb;
  unsigned char busy;
  unsigned a : 1;
  unsigned b : 2;
  unsigned c : 1;
  const char **az;
};

struct Signed {
  signed int x : 5;
  unsigned int y : 7;
  int z;
};

static struct Signed gs = {-3, 100, 7};

int main(void) {
  struct Mixed s = {1, 0, 1, 0, 0, 0, 0};
  struct Signed t = {-3, 100, 7};
  if (sizeof(struct Mixed) != 16 || sizeof(struct Signed) != 8)
    return 1;
  if (s.iDb != 0 || s.busy != 1 || s.tnum != 1)
    return 2;

  s.a = 1;
  s.b = 3;
  s.b += 1;
  s.c++;
  if (s.a != 1 || s.b != 0 || s.c != 1)
    return 3;
  s.iDb = 5;
  s.busy = 1;
  if (s.iDb != 5 || s.busy != 1 || s.tnum != 1)
    return 4;

  if (t.x != -3 || t.y != 100 || t.z != 7)
    return 5;
  if (gs.x != -3 || gs.y != 100 || gs.z != 7)
    return 6;

  t.x = 15;
  if (t.x != 15)
    return 7;
  t.x++;
  if (t.x != -16)
    return 8;
  t.y = 127;
  t.y++;
  if (t.y != 0)
    return 9;
  return 0;
}
