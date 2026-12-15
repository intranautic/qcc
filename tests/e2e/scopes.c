int value;

int main(void) {
  value = 7;
  int sum = value;
  {
    int value = 11;
    for (int i = 0; i < 3; i++) {
      int value = i * i;
      sum += value;
    }
    sum += value;
  }
  return sum != 23 || value != 7;
}
