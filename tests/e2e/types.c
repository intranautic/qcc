int next(void) {
  static int c = 5;
  c += 2;
  return c;
}

unsigned int mix(unsigned int x, unsigned int y) {
  if (x > y) return x / y + (x % y) + (x >> 1);
  return (0u - 1u) > 5u;
}

long long big(long long x, long long y) {
  long long z = x * y - 10000000000LL;
  if (z > 0) return z % 251;
  return z + 300;
}

int g = 4;

int main(void) {
  long long v = 100000LL;
  g += next();
  return (int)(big(v, v) % 100) + (int)(mix(4000000000u, 12345u) & 31) + g;
}
