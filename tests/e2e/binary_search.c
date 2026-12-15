int search(int *data, int length, int target) {
  int lo = 0, hi = length;
  while (lo < hi) {
    int mid = lo + (hi - lo) / 2;
    if (data[mid] == target) return mid;
    if (data[mid] < target) lo = mid + 1;
    else hi = mid;
  }
  return -1;
}

void *malloc(unsigned long size);
void free(void *ptr);

int main(void) {
  int *data = malloc(12 * sizeof(int));
  if (!data) return 1;
  for (int i = 0; i < 12; i++) data[i] = 3 * i;
  int failed = search(data, 12, 33) != 11 || search(data, 12, 0) != 0
      || search(data, 12, 14) != -1 || search(data, 0, 0) != -1;
  free(data);
  return failed;
}
