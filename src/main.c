#include <stdio.h>

#include "qcc/qcc.h"

/* compile one input file; returns the process exit status for it */
static int compile_file(const char* file) {
  Unit* unit;
  int status;

  unit = unit_create();
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }

  status = unit_compile(unit);
  if (status == 0)
    ast_dump(unit->tree, 0);
  else if (status < 0)
    status = 1;

  unit_destroy(unit);
  return status;
}

int main(int argc, char** argv) {
  Config* config;
  int status = 0;
  size_t i;

  logger_init();
  logger_register("default", LOG_INFO, stderr);

  config = config_parse(argc, argv);
  if (!config) {
    fputs("qcc: error: out of memory\n", stderr);
    logger_destroy();
    return 1;
  }

  switch (config->status) {
  case CONFIG_HELP:
    config_usage(stdout);
    status = 0;
    break;
  case CONFIG_VERSION:
    printf("qcc %s\n", QCC_VERSION);
    status = 0;
    break;
  case CONFIG_USAGE_ERROR:
    config_usage(stderr);
    status = 2;
    break;
  case CONFIG_UNIMPLEMENTED:
    fprintf(stderr, "qcc: error: option not implemented yet: %s\n",
            config->error_opt);
    status = 2;
    break;
  case CONFIG_OK:
    for (i = 0; i < config->input_count; i++) {
      status = compile_file(config->inputs[i]);
      if (status != 0)
        break; /* stop at the first failing input */
    }
    break;
  }

  config_release(config);
  logger_destroy();
  return status;
}
