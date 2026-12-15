#include <stdio.h>

#include "qcc/qcc.h"

int main(int argc, char** argv) {
  Unit* unit;
  int status;

  (void)argc;

  logger_init();
  logger_register("default", LOG_INFO, stderr);

  if (!argv[1]) {
    fputs("usage: qcc <source-file>\n", stderr);
    logger_destroy();
    return 2;
  }

  unit = unit_create();
  if (!unit || unit_register(unit, argv[1]) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", argv[1]);
    unit_destroy(unit);
    logger_destroy();
    return 1;
  }

  status = unit_compile(unit);
  if (status == 0)
    ast_dump(unit->tree, 0);
  else if (status < 0)
    status = 1;

  unit_destroy(unit);
  logger_destroy();
  return status;
}
