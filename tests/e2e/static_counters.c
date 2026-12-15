int up(void) {
  static int count = 1;
  return ++count;
}

int down(void) {
  static int count = 10;
  return --count;
}

int main(void) {
  if (up() != 2 || down() != 9) return 1;
  return up() != 3 || down() != 8;
}
