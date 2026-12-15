int main(void) {
  int i = 0, j = 10, sum = 0;
  for (; i < j; i++, j--) sum += j - i;
  int last = (i += 2, i * j);
  return last != 35 || sum != 30;
}
