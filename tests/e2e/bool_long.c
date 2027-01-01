/* _Bool conversion of 64-bit values: a nonzero 64-bit value whose low 32
 * bits are zero must still convert to 1. */
int putchar(int c);

int main(void) {
  long l = 0x100000000L;
  unsigned long ul = 0x100000000UL;
  void *p = (void *)0x100000000UL;
  volatile long vl = 0x100000000L;
  _Bool bl = l;
  _Bool bul = ul;
  _Bool bp = (_Bool)p;
  _Bool bvl = vl;
  int ok = bl && bul && bp && bvl;
  putchar('0' + (bl != 0));
  putchar('0' + (bul != 0));
  putchar('0' + (bp != 0));
  putchar('0' + (bvl != 0));
  putchar('\n');
  return ok ? 0 : 1;
}
