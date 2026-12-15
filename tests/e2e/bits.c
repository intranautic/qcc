int main(void) {
  unsigned int x = 0xABCD;
  x ^= 0xFF;
  x &= ~0xF00;
  x |= 0x500;
  return (x >> 8) != 0xA5 || (x & 255) != 0x32 || (x << 1) != 0x14A64;
}
