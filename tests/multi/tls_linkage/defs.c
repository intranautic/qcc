#include "shared.h"

_Thread_local int shared_tls = 5;
static _Thread_local int hidden_tls = 1;

int bump_tls(int value) {
  shared_tls += value;
  hidden_tls += value;
  return shared_tls + hidden_tls * 100;
}

int read_tls(void) {
  return shared_tls + hidden_tls * 10;
}
