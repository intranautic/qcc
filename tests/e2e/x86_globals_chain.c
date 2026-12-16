#include <stdio.h>

struct Node {
  int v;
  struct Node *next;
};

struct Node n2 = {2, 0};
struct Node n1 = {1, &n2};
const char *words[] = {"zero", "one", "two", "three"};
int matrix[3][3] = {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}};
static long zeroes[10];

static int helper(void) {
  static int arr[4] = {9, 8, 7, 6};
  static int idx;
  return arr[idx++ % 4];
}

int main(void) {
  printf("%d %d %s %s %d %d\n", n1.v, n1.next->v, words[0], words[3],
         matrix[1][2], (int)zeroes[9]);
  int a = helper();
  int b = helper();
  int c = helper();
  int d = helper();
  printf("%d %d %d %d\n", a, b, c, d);
  return 0;
}
