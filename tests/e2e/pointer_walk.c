void *malloc(unsigned long size);
void free(void *ptr);

int sum(int *p, int *end) {
  int total = 0;
  while (p != end) {
    total += *p;
    p++;
  }
  return total;
}

int main(void) {
  int *a = malloc(5 * sizeof(int));
  if (!a) return 1;
  for (int i = 0; i < 5; i++) a[i] = i + 1;
  int failed = sum(a + 1, a + 5) != 14;
  free(a);
  return failed;
}
