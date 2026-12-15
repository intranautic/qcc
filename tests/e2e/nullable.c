int read_or(int *p, int fallback) {
  return p ? *p : fallback;
}

int main(void) {
  int x = 42;
  int *p = 0;
  if (read_or(p, -1) != -1) return 1;
  p = &x;
  return read_or(p, -1) != 42;
}
