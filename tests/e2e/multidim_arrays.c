#include <stdio.h>

static int sum_row(const int* row, int n) {
  int total = 0;
  for (int i = 0; i < n; i++)
    total += row[i];
  return total;
}

int main(void) {
  int grid[3][4] = {
    {1, 2, 3, 4},
    {5, 6, 7, 8},
    {9, 10, 11, 12}
  };
  int total = 0;
  for (int r = 0; r < 3; r++) {
    int row = sum_row(grid[r], 4);
    printf("row %d: %d\n", r, row);
    total += row;
  }
  printf("total: %d\n", total);
  return 0;
}
