#include <stdio.h>
#include <string.h>

static long locals(int n) {
  int arr[64];
  char text[128];
  for (int i = 0; i < 64; i++)
    arr[i] = n + i * 3;
  strcpy(text, "stack");
  if (n <= 0)
    return (long)text[0] - 's';
  return arr[63] + locals(n - 1);
}

int main(void) {
  long v = locals(4);
  int a[7];
  long b[5];
  unsigned long pa = (unsigned long)a;
  unsigned long pb = (unsigned long)b;
  printf("%ld %lu %lu %d\n", v, pb % 8, pa % 4, (int)sizeof(b));
  return 0;
}
