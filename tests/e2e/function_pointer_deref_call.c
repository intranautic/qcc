typedef int (*IntFn)(int);

static int inc(int x) {
  return x + 1;
}

static int invoke_through_void(void *p) {
  return (**(IntFn *)p)(41);
}

int main(void) {
  IntFn fn = inc;
  if (fn(1) != 2)
    return 1;
  if ((*fn)(2) != 3)
    return 2;
  if (invoke_through_void(&fn) != 42)
    return 3;
  return 0;
}
