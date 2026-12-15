void *malloc(unsigned long size);
void free(void *ptr);

int main(void) {
  int *marked = malloc(50 * sizeof(int));
  if (!marked) return 1;
  for (int i = 0; i < 50; i++) marked[i] = 0;
  int count = 0;
  for (int p = 2; p < 50; p++) {
    if (marked[p]) continue;
    count++;
    for (int j = p * p; j < 50; j += p) marked[j] = 1;
  }
  int failed = count != 15;
  free(marked);
  return failed;
}
