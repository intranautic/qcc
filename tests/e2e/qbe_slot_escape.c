/* Regression: taking the address of a local and carrying it through a loop
 * phi used to trigger QBE 1.2's coalesce assertion on the dead stack slot. */
static int carry_local_address(int n, int *fallback) {
  int x = 5;
  int *p = fallback;
  int i;
  for (i = 0; i < n; i++)
    p = &x;
  return p != 0;
}

static int carry_offset_address(int n) {
  int a[2];
  int *p = 0;
  int i;
  a[0] = 1;
  a[1] = 2;
  for (i = 0; i < n; i++)
    p = &a[1];
  return p != 0;
}

int main(void) {
  if (!carry_local_address(2, 0))
    return 1;
  if (carry_local_address(0, 0))
    return 2;
  if (!carry_offset_address(2))
    return 3;
  return 0;
}
