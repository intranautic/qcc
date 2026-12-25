#include <x86intrin.h>

int main(void) {
  volatile unsigned long long t;
  _mm_lfence();
  t = __rdtsc();
  _mm_lfence();
  if (__builtin_expect(2 + 2, 4) != 4)
    return 1;
  return t == 0 ? 2 : 0;
}
