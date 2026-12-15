#include <stdlib.h>
#include <string.h>

#include "qcc/config.h"

/* one row per recognized option */
static const struct opt {
  const char* name;      /* canonical spelling used in diagnostics */
  const char* long_name; /* match key including "--", NULL when short only */
  char short_name;       /* match key without "-", 0 when long only */
  int takes_argument;    /* the option consumes the next argv element */
  int implemented;       /* 0: recognized but rejected as unimplemented */
  ConfigStatus status;   /* status reported for an accepted option */
} OPTIONS[] = {
    {"--help", "--help", 'h', 0, 1, CONFIG_HELP},
    {"--version", "--version", 0, 0, 1, CONFIG_VERSION},
    {"--dump-ir", "--dump-ir", 0, 0, 0, CONFIG_OK},
    {"-c", NULL, 'c', 0, 0, CONFIG_OK},
    {"-S", NULL, 'S', 0, 0, CONFIG_OK},
    {"-E", NULL, 'E', 0, 0, CONFIG_OK},
    {"-I", NULL, 'I', 1, 0, CONFIG_OK},
};

static const struct opt* find_long(const char* arg) {
  size_t i;

  for (i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++)
    if (OPTIONS[i].long_name && strcmp(arg, OPTIONS[i].long_name) == 0)
      return &OPTIONS[i];
  return NULL;
}

static const struct opt* find_short(const char* arg) {
  size_t i;

  if (arg[2] != '\0') /* only exact "-x" spellings, no clusters */
    return NULL;
  for (i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++)
    if (OPTIONS[i].short_name && arg[1] == OPTIONS[i].short_name)
      return &OPTIONS[i];
  return NULL;
}

/* append an owned copy of file to the input list, 0 on success */
static int push_input(Config* config, size_t* capacity, const char* file) {
  char* copy;

  if (config->input_count == *capacity) {
    size_t capacity_next = *capacity ? *capacity * 2 : 4;
    char** inputs = (char**)realloc(config->inputs, capacity_next * sizeof *inputs);

    if (!inputs)
      return -1;
    config->inputs = inputs;
    *capacity = capacity_next;
  }
  copy = (char*)malloc(strlen(file) + 1);
  if (!copy)
    return -1;
  strcpy(copy, file);
  config->inputs[config->input_count++] = copy;
  return 0;
}

Config* config_parse(int argc, char** argv) {
  Config* config;
  size_t capacity = 0;
  int no_more_options = 0;
  int i;

  config = (Config*)calloc(1, sizeof *config);
  if (!config)
    return NULL;
  config->mode = CONFIG_MODE_COMPILE;

  for (i = 1; i < argc; i++) {
    const char* arg = argv[i];
    const struct opt* option;

    if (strcmp(arg, "-") == 0) {
      /* stdin is not a supported input */
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (no_more_options || arg[0] != '-') {
      if (push_input(config, &capacity, arg) != 0) {
        config_release(config);
        return NULL;
      }
      continue;
    }

    if (strcmp(arg, "--") == 0) {
      no_more_options = 1;
      continue;
    }

    option = arg[1] == '-' ? find_long(arg) : find_short(arg);
    if (!option) {
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (option->takes_argument) {
      /* the argument is consumed verbatim, never inspected */
      if (i + 1 >= argc) {
        config->status = CONFIG_USAGE_ERROR;
        return config;
      }
      i++;
    }

    if (!option->implemented) {
      config->status = CONFIG_UNIMPLEMENTED;
      config->error_opt = option->name;
      return config;
    }

    config->status = option->status;
    return config;
  }

  if (config->input_count == 0)
    config->status = CONFIG_USAGE_ERROR;

  return config;
}

void config_release(Config* config) {
  size_t i;

  if (!config)
    return;
  for (i = 0; i < config->input_count; i++)
    free(config->inputs[i]);
  free(config->inputs);
  free(config);
}

void config_usage(FILE* out) {
  fputs("usage: qcc <source-file>\n", out);
}
