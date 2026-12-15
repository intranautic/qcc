int power(int base, int exponent) {
  int result = 1;
  while (exponent > 0) {
    if (exponent & 1) result *= base;
    exponent >>= 1;
    if (exponent) base *= base;
  }
  return result;
}

int main(void) {
  return power(7, 0) != 1 || power(-3, 5) != -243
      || power(2, 20) != 1048576;
}
