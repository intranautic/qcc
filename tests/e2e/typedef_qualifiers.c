typedef struct Pair {
  int x;
  int y;
} Pair;
typedef int Word;

static Pair sum_pair(Pair const *a, const Pair *b) {
  Pair out;
  out.x = a->x + b->x;
  out.y = a->y + b->y;
  return out;
}

static int read_word(Word const *p) {
  return *p;
}

int main(void) {
  Pair a = {2, 3};
  Pair b = {5, 7};
  Pair r = sum_pair(&a, &b);
  Word w = 11;
  if (r.x != 7 || r.y != 10)
    return 1;
  return read_word(&w) == 11 ? 0 : 2;
}
