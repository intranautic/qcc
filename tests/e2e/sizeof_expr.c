int main(void) {
  int i = 1;
  int size = sizeof(i++);
  return i != 1 || size != sizeof(int) || sizeof(int[7]) / sizeof(int) != 7;
}
