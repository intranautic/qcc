struct S1 {
  signed f0 : 1;
  signed : 0;
  unsigned f1 : 26;
  long long f2;
  unsigned f3 : 19;
  signed f4 : 20;
  unsigned short f5;
};

static struct S1 g = {-0, 6134, 0L, 661, 382, 0x8D4CL};

int main(void) {
  struct S1 l = {-0, 6134, 0L, 661, 382, 0x8D4CL};
  if (sizeof(struct S1) != 32)
    return 1;
  if (g.f2 != 0 || g.f5 != 0x8D4C)
    return 2;
  if (l.f2 != 0 || l.f5 != 0x8D4C)
    return 3;
  return 0;
}
