#include <stdio.h>

static int data[5] = {10, 20, 30, 40, 50};
static int *mid = &data[2];
static int *end = data + 4;
static int *start = &data[0] + 1;

struct Link {
  int *p;
  int v;
};

static struct Link link = {&data[1], 7};

int main(void) {
  printf("%d %d %d %d %d\n", *mid, *end, *start, *link.p, link.v);
  return 0;
}
