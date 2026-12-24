/* Regression: QBE emitter auxiliary-name storage must stay stable across
 * reallocations while a comparison operand is being emitted. */
int g;
int f0(long x) { return x != 0; }
int f1(long x) { return x != 0; }
int f2(long x) { return x != 0; }
int f3(long x) { return x != 0; }
int f4(long x) { return x != 0; }
int f5(long x) { return x != 0; }
int f6(long x) { return x != 0; }
int f7(long x) { return x != 0; }
int f8(long x) { return x != 0; }
int f9(long x) { return x != 0; }
int f10(long x) { return x != 0; }
int f11(long x) { return x != 0; }
int f12(long x) { return x != 0; }
int f13(long x) { return x != 0; }
int f14(long x) { return x != 0; }
int f15(long x) { return x != 0; }
int f16(long x) { return x != 0; }
int f17(long x) { return x != 0; }
int f18(long x) { return x != 0; }
int f19(long x) { return x != 0; }
int f20(long x) { return x != 0; }
int f21(long x) { return x != 0; }
int f22(long x) { return x != 0; }
int f23(long x) { return x != 0; }
int f24(long x) { return x != 0; }
int f25(long x) { return x != 0; }
int f26(long x) { return x != 0; }
int f27(long x) { return x != 0; }
int f28(long x) { return x != 0; }
int f29(long x) { return x != 0; }
int f30(long x) { return x != 0; }

int p(long a0, long a1, long a2, long a3, long a4, long a5, long a6, long a7,
      long a8, long a9) {
  long t = a0 + 1;
  if (&g != (void *)0)
    return (int)t;
  return 0;
}

int main(void) {
  return p(0, 1, 2, 3, 4, 5, 6, 7, 8, 9) ? 0 : 1;
}
