void *malloc(unsigned long size);
void free(void *ptr);

void reverse(int *a, int n) {
  for (int i = 0; i < n / 2; i++) {
    int tmp = a[i];
    a[i] = a[n - 1 - i];
    a[n - 1 - i] = tmp;
  }
}

int main(void) {
  int *a = malloc(7 * sizeof(int));
  if (!a) return 1;
  for (int i = 0; i < 7; i++) a[i] = i;
  reverse(a, 7);
  reverse(a + 1, 4);
  int failed = a[0] != 6 || a[1] != 2 || a[2] != 3 || a[3] != 4
      || a[4] != 5 || a[5] != 1 || a[6] != 0;
  free(a);
  return failed;
}
