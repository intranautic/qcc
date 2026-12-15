#include <stdio.h>
#include <string.h>

int main(void) {
  const char *magic = "\x7f\x45\x4c\x46";
  const char *mixed = "A\102\x43\n\t\"\\";
  char buffer[4];
  memcpy(buffer, magic, 4);
  printf("%d %d %d %d %d %zu %s",
    (unsigned char)buffer[0], (unsigned char)buffer[1],
    (unsigned char)buffer[2], (unsigned char)buffer[3],
    memcmp(buffer, magic, 4) == 0,
    strlen(mixed), mixed);
  return 0;
}
