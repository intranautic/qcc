void *malloc(unsigned long size);
void free(void *ptr);

void fill(int *a) {
  for (int i = 1; i < 9; i++) a[i] = 11;
}

void mix(int *a) {
  for (int i = 1; i < 9; i++) a[i] ^= 3;
  for (int i = 1; i < 9; i++) a[i] = a[i] | 5;
  for (int i = 1; i < 9; i++) a[i] &= 15;
}

int weighted(int *a) {
  int result = 0;
  for (int i = 1; i < 9; i++) result += i * a[i];
  return result;
}

int main(void) {
  int *a = malloc(10 * sizeof(int));
  if (!a) return 1;
  a[0] = 27;
  a[9] = 42;
  fill(a);
  for (int i = 1; i < 9; i++) a[i] += i;
  mix(a);
  int failed = a[0] != 27 || a[9] != 42;
  for (int i = 1; i < 9; i++)
    if (a[i] != ((((11 + i) ^ 3) | 5) & 15)) failed = 1;
  /* This dependence must see each preceding store in scalar order. */
  for (int i = 1; i < 9; i++) a[i] = a[i - 1] + 1;
  if (weighted(a) != 1176) failed = 1;
  free(a);
  return failed;
}
