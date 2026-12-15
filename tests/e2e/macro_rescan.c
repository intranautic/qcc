#define APPLY(f, x) f(x)
#define DOUBLE(x) ((x) + (x))
#define OP DOUBLE

int first(void) {
  return APPLY(OP, 2 + 3);
}

#undef OP
#define OP(x) ((x) - 1)

int main(void) {
  return first() != 10 || APPLY(OP, DOUBLE(4)) != 7;
}
