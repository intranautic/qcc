int pack(int a, int b, int c) {
  return 100 * a + 10 * b + c;
}

int main(void) {
  int x = pack(pack(1, 2, 3), pack(4, 5, 6), pack(7, 8, 9));
  return x != 17649;
}
