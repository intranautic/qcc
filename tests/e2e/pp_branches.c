#define LEVEL 3
#if LEVEL < 2
#define RESULT 1
#elif LEVEL == 3
#ifndef DISABLE
#define RESULT 42
#else
#define RESULT 2
#endif
#else
#define RESULT 3
#endif

int main(void) {
  return RESULT != 42;
}
