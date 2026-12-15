int main(void) {
  int i = 5;
  int a = i++;
  int b = ++i;
  int c = i--;
  int d = --i;
  return a != 5 || b != 7 || c != 7 || d != 5 || i != 5;
}
