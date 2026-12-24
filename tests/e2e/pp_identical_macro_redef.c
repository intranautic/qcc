#define EMPTY()
#define EMPTY()
#define EMPTY_FN(x) ((x) + 1)
#define EMPTY_FN(x) ((x) + 1)
#define VALUE 7
#define VALUE  7

int main(void) {
  int a = EMPTY_FN(VALUE);
  EMPTY();
  return a == 8 ? 0 : 1;
}
