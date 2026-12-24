static const char *this_name(void) {
  return __func__;
}

static int same(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

int main(void) {
  if (!same(this_name(), "this_name"))
    return 1;
  return 0;
}
