#include "constants.h"
#include "constants.h"

#define STRINGIFY(x) #x
#define EXPAND(x) STRINGIFY(x)

int puts(const char *s);

int main(void) {
  puts(EXPAND(LIMIT));
  return next(LIMIT) != 43;
}
