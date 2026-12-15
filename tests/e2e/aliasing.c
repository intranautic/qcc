int update(int *a, int *b) {
  *a += 3;
  *b *= 2;
  return *a;
}

int main(void) {
  int x = 4;
  int *p = &x;
  int **q = &p;
  return update(*q, &x) != 14 || x != 14;
}
