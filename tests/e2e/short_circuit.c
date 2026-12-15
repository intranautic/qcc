int calls;

int tick(void) {
  calls++;
  return calls;
}

int main(void) {
  int x = 0;
  if (x && tick()) return 1;
  if (!x || tick()) x = 1;
  int y = x ? tick() : 99;
  return y != 1 || calls != 1;
}
