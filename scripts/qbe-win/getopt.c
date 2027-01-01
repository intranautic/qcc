/* Minimal POSIX getopt for building QBE with MSVC-compatible compilers. */
#include "getopt.h"

#include <string.h>

char *optarg;
int optind = 1;
static int optpos = 1;

int getopt(int argc, char *const argv[], const char *optstring) {
  const char *arg;
  const char *p;
  int c;

  if (optind >= argc)
    return -1;
  arg = argv[optind];
  if (!arg || arg[0] != '-' || arg[1] == '\0')
    return -1;
  if (strcmp(arg, "--") == 0) {
    optind++;
    return -1;
  }
  if (optpos == 0)
    optpos = 1;
  c = (unsigned char)arg[optpos];
  p = strchr(optstring, c);
  if (!p || c == ':') {
    optpos++;
    if (arg[optpos] == '\0') {
      optind++;
      optpos = 1;
    }
    return '?';
  }
  if (p[1] == ':') {
    if (arg[optpos + 1] != '\0') {
      optarg = (char *)&arg[optpos + 1];
      optind++;
      optpos = 1;
    } else {
      optind++;
      optpos = 1;
      if (optind >= argc)
        return '?';
      optarg = (char *)argv[optind++];
    }
  } else {
    optpos++;
    if (arg[optpos] == '\0') {
      optind++;
      optpos = 1;
    }
  }
  return c;
}
