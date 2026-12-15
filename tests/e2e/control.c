int pick(int x) {
  switch (x) {
  case 0:
  case 1: return 10;
  case 2: x += 3;
  case 3: return x + 20;
  default: return 99;
  }
}

int main(void) {
  int i = 0, s = 0;
  do { s += i; i++; } while (i < 3);
  while (i < 6) {
    if (i == 4) { i++; continue; }
    s += pick(i);
    i++;
    if (s > 10000) break;
  }
  goto done;
  s = 0;
done:
  return s % 200;
}
