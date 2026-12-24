int f(int x) {
  int c = 1;
  int v = 0;
  while (c) {
    v = 1;
    break;
  }
  return v + x;
}
int main(void) { return f(0) != 1; }
