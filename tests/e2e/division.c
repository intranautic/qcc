int check(int x, int y, int q, int r) {
  return x / y == q && x % y == r && q * y + r == x;
}

int main(void) {
  return !(check(-17, 5, -3, -2) && check(17, -5, -3, 2)
           && check(-17, -5, 3, -2));
}
