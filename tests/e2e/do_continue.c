int main(void) {
  int i = 0, sum = 0;
  do {
    i++;
    if (i % 2 == 0) continue;
    sum += i;
  } while (i < 6);
  return i != 6 || sum != 9;
}
