int swap(int *a, int *b) {
  int t = *a;
  *a = *b;
  *b = t;
  return 0;
}

int main(void) {
  int x = 3, y = 7;
  int *p = &x;
  int *q = 0;
  swap(&x, &y);
  *p += 4;
  q = &y;
  q++;
  l:
  return (x * 10 + y) + (p == &x) + (q - &y) + (long)(q - (&y + 1));
}
