typedef struct Pair {
  int x;
  int y;
} Pair;

int main(void) {
  return sizeof(Pair) < 2 * sizeof(int);
}
