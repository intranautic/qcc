#include <stdlib.h>
#include <string.h>

#include "qcc/path.h"

char *path_join(const char *dir, const char *name) {
  size_t d, n;
  char *out;

  if (!name)
    return NULL;
  if (!dir || !*dir)
    return strdup(name);
  d = strlen(dir);
  n = strlen(name);
  out = (char *)malloc(d + 1 + n + 1);
  if (!out)
    return NULL;
  memcpy(out, dir, d);
  if (dir[d - 1] != '/')
    out[d++] = '/';
  memcpy(out + d, name, n + 1);
  return out;
}
