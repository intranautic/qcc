#define JOIN(a, b) a ## b
#define SQUARE(x) ((x) * (x))
#define ENABLE 1

#if defined(ENABLE) && ENABLE
#define SCALE 3
#else
#define SCALE 0
#endif

int main(void) {
  int JOIN(val, ue) = 2;
  return SQUARE(value + SCALE) != 25;
}
