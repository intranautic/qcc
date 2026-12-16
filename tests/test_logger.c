#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/logger.h"

int main(void) {
  char* buffer = NULL;
  size_t length = 0;
  FILE* output;
  size_t before;

  assert(logger_init() != 0);
  assert(logger_info("ignored before registration %d", 1) == 0);
  output = open_memstream(&buffer, &length);
  assert(output != NULL);
  assert(logger_register("test", LOG_INFO, output) == 0);
  assert(logger_getlevel("test") == LOG_INFO);

  assert(logger_info("hello %d", 42) > 0);
  assert(fflush(output) == 0);
  assert(length > 0);
  assert(strstr(buffer, "hello 42") != NULL);
  assert(strstr(buffer, "[INFO]") != NULL);

  logger_setlevel("test", LOG_ERROR);
  assert(logger_getlevel("test") == LOG_ERROR);
  before = length;
  assert(logger_info("hidden") == 0);
  assert(fflush(output) == 0);
  assert(length == before);

  assert(logger_error("boom %s", "now") > 0);
  assert(fflush(output) == 0);
  assert(strstr(buffer, "boom now") != NULL);
  assert(strstr(buffer, "[ERROR]") != NULL);

  fclose(output);
  free(buffer);
  logger_destroy();
  return 0;
}
