int main(void) {
  unsigned char low = 250;
  short delta = -7;
  long sum = (long)low + delta;
  return sum != 243;
}
