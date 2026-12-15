int main(void) {
  int x = 40, y = 9;
  int *p = &x;
  *p += y;
  *p /= 7;
  *p *= 6;
  *p %= 11;
  *p <<= 2;
  *p >>= 1;
  return x != 18 || y != 9;
}
