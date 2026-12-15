int printf(const char *format, ...);

int main(void) {
  return printf("%d + %d = %d\n", 17, 25, 42) != 13;
}
