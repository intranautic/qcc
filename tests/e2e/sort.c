void *malloc(unsigned long size);
void free(void *ptr);

int main(void) {
  int *a = malloc(6 * sizeof(int));
  if (!a) return 1;
  a[0] = 5;
  a[1] = -2;
  a[2] = 5;
  a[3] = 1;
  a[4] = 0;
  a[5] = 3;
  for (int i = 1; i < 6; i++) {
    int key = a[i];
    int j = i;
    while (j > 0 && a[j - 1] > key) {
      a[j] = a[j - 1];
      j--;
    }
    a[j] = key;
  }
  int failed = a[0] != -2 || a[1] != 0 || a[2] != 1
      || a[3] != 3 || a[4] != 5 || a[5] != 5;
  free(a);
  return failed;
}
