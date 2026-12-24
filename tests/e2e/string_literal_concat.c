static const char *first(void) {
  return "hello " "world";
}

static const char *second(void) {
  return "sqlite " "shell";
}

int main(void) {
  const char *a = first();
  const char *b = second();
  if (a[0] != 'h' || a[6] != 'w')
    return 1;
  if (b[0] != 's' || b[7] != 's')
    return 2;
  return 0;
}
