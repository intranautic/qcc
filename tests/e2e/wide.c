long scale(long x) {
  return x * 65536;
}

int main(void) {
  long x = scale(65536);
  return x / 65536 != 65536 || x <= 0;
}
