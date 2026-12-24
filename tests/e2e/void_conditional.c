static int called;

static void mark(void) {
  called = 1;
}

int main(void) {
  int flag = 1;
  flag ? mark() : (void)0;
  if (!called)
    return 1;
  flag = 0;
  flag ? mark() : (void)0;
  return called == 1 ? 0 : 2;
}
