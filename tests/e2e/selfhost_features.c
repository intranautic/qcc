#include <stdarg.h>
#include <stdio.h>

struct Pair {
  int a;
  long b;
};

static int format_buf(char *out, size_t n, const char *fmt, ...) {
  va_list ap;
  int result;
  va_start(ap, fmt);
  result = vsnprintf(out, n, fmt, ap);
  va_end(ap);
  return result;
}

static struct Pair copy_pair(struct Pair *src) {
  struct Pair tmp = *src;
  return tmp;
}

int table[] = {3, 1, 4, 1, 5};

int main(void) {
  struct Pair p = {7, 11};
  struct Pair q = copy_pair(&p);
  char name[] = "abc";
  char small = -2;
  long wide = (long)(unsigned int)4294967295U;
  int local[] = {1, 2, 3};
  char line[64];
  int n = format_buf(line, sizeof line, "%s:%d:%ld", name, q.a, q.b);
  printf("%d|%d|%ld|%ld|%ld|%ld|%ld|%d|%s\n",
    (int)(sizeof table / sizeof table[0]),
    (int)(sizeof local / sizeof local[0]),
    (long)(unsigned char)small, wide,
    (long)sizeof((int[]){4, 5, 6}),
    (long)q.b, (long)n, local[2], line);
  return 0;
}
