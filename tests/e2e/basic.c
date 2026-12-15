int puts(char *s);

int fact(int n) {
  if (n <= 1) return 1;
  return n * fact(n - 1);
}

int main(void) {
  int i;
  int sum = 0;
  for (i = 0; i < 5; i++) sum += i;
  if (sum == 10) puts("ok");
  return fact(6);
}
