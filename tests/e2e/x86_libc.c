#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct {
  int key;
  char tag;
} Item;

static int cmp_int(const void *pa, const void *pb) {
  int a = *(const int *)pa;
  int b = *(const int *)pb;
  return (a > b) - (a < b);
}

static int cmp_item(const void *pa, const void *pb) {
  const Item *a = pa;
  const Item *b = pb;
  if (a->key != b->key)
    return a->key < b->key ? -1 : 1;
  return a->tag - b->tag;
}

int main(void) {
  int v[] = {5, -2, 9, 0, 5, 1, -7, 3};
  qsort(v, sizeof v / sizeof v[0], sizeof v[0], cmp_int);
  for (int i = 0; i < 8; i++)
    printf("%d%c", v[i], i == 7 ? '\n' : ' ');

  Item items[] = {{3, 'b'}, {1, 'z'}, {3, 'a'}, {2, 'q'}, {1, 'a'}};
  qsort(items, 5, sizeof items[0], cmp_item);
  for (int i = 0; i < 5; i++)
    printf("%d%c ", items[i].key, items[i].tag);
  printf("\n");

  char buf[32];
  memset(buf, 0, sizeof buf);
  strcat(buf, "hello");
  strcat(buf, " world");
  char *pos = strchr(buf, 'w');
  char *end = 0;
  long value = strtol("12345xyz", &end, 10);
  printf("%s %ld %s %d %d %ld %ld\n", buf, (long)(pos - buf), end,
         strcmp("abc", "abd") < 0, memcmp("abc", "abcd", 3) == 0,
         value, (long)strlen(buf));

  char *copy = malloc(strlen(buf) + 1);
  if (!copy)
    return 1;
  strcpy(copy, buf);
  copy[0] = 'H';
  printf("%s %s\n", buf, copy);
  free(copy);

  uint32_t x = 0x12345678u;
  uint8_t bytes[4];
  memcpy(bytes, &x, 4);
  printf("%x %x %llu\n", bytes[0], bytes[3],
         (unsigned long long)INT64_MAX);
  return 0;
}
