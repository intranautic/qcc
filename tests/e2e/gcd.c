int gcd(int a, int b) {
  while (b) {
    int remainder = a % b;
    a = b;
    b = remainder;
  }
  return a;
}

int main(void) {
  return gcd(48, 18) != 6 || gcd(0, 19) != 19 || gcd(17, 13) != 1;
}
