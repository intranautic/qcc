unsigned int rotate(unsigned int x, int n) {
  return (x << n) | (x >> (32 - n));
}

int main(void) {
  unsigned int x = 0x81234567u;
  unsigned int y = rotate(x, 4);
  return y != 0x12345678u || rotate(y, 28) != x;
}
