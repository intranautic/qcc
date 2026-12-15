int trace;

int mark(int n) {
  trace = trace * 10 + n;
  return n;
}

int choose(int n) {
  return n < 0 ? mark(1) : n == 0 ? mark(2) : mark(3);
}

int main(void) {
  if (choose(0) != 2) return 1;
  if (choose(5) != 3) return 2;
  if (choose(-7) != 1) return 3;
  return trace != 231;
}
