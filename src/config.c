#include <glob.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "qcc/config.h"

/* one row per recognized option */
static const struct opt {
  const char* name;      /* canonical spelling used in diagnostics */
  const char* long_name; /* match key including "--", NULL when short only */
  char short_name;       /* match key without "-", 0 when long only */
  int takes_argument;    /* the option consumes the next argv element */
  int implemented;       /* 0: recognized but rejected as unimplemented */
} OPTIONS[] = {
    {"--help", "--help", 'h', 0, 1},
    {"--version", "--version", 0, 0, 1},
    {"--dump-ir", "--dump-ir", 0, 0, 1},
    {"--keep-temps", "--keep-temps", 0, 0, 1},
    {"-c", NULL, 'c', 0, 1},
    {"-S", NULL, 'S', 0, 1},
    {"-E", NULL, 'E', 0, 1},
    {"-I", NULL, 'I', 1, 1},
    {"-o", NULL, 'o', 1, 1},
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

static int push_string(char*** list, size_t* count, size_t* capacity,
  const char* text) {
  char* copy;

  if (*count == *capacity) {
    size_t next = *capacity ? *capacity * 2 : 4;
    char** grown = (char**)realloc(*list, next * sizeof *grown);

    if (!grown)
      return -1;
    *list = grown;
    *capacity = next;
  }
  copy = (char*)malloc(strlen(text) + 1);
  if (!copy)
    return -1;
  strcpy(copy, text);
  (*list)[(*count)++] = copy;
  return 0;
}

static int push_input(Config* config, size_t* capacity, const char* file) {
  return push_string(&config->inputs, &config->input_count, capacity, file);
}

static int push_include(Config* config, size_t* capacity, const char* dir) {
  return push_string(&config->include_paths, &config->include_count, capacity,
    dir);
}

static int add_system_dir(Config* config, size_t* cap, const char* dir) {
  struct stat st;

  if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
    return 0;
  return push_string(&config->system_include_paths,
    &config->system_include_count, cap, dir);
}

static int seed_system_paths(Config* config) {
  static const char* const dirs[] = {
    "/usr/local/include",
    "/usr/include",
#if defined(__x86_64__)
    "/usr/include/x86_64-linux-gnu",
#elif defined(__aarch64__)
    "/usr/include/aarch64-linux-gnu",
#elif defined(__riscv)
    "/usr/include/riscv64-linux-gnu",
#endif
  };
  static const char* const builtin_patterns[] = {
#if defined(__x86_64__)
    "/usr/lib/gcc/x86_64-pc-linux-gnu/*/include",
    "/usr/lib/gcc/x86_64-pc-linux-gnu/*/include-fixed",
    "/usr/lib/gcc/x86_64-linux-gnu/*/include",
    "/usr/lib/gcc/x86_64-linux-gnu/*/include-fixed",
#elif defined(__aarch64__)
    "/usr/lib/gcc/aarch64-linux-gnu/*/include",
    "/usr/lib/gcc/aarch64-pc-linux-gnu/*/include",
    "/usr/lib/gcc/aarch64-linux-gnu/*/include-fixed",
#elif defined(__riscv)
    "/usr/lib/gcc/riscv64-linux-gnu/*/include",
    "/usr/lib/gcc/riscv64-linux-gnu/*/include-fixed",
#endif
  };
  size_t cap = 0;
  size_t i;

  for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++)
    if (add_system_dir(config, &cap, dirs[i]) != 0)
      return -1;

  for (i = 0; i < sizeof builtin_patterns / sizeof builtin_patterns[0]; i++) {
    glob_t gl;
    if (glob(builtin_patterns[i], 0, NULL, &gl) == 0) {
      for (size_t k = 0; k < gl.gl_pathc; k++)
        if (add_system_dir(config, &cap, gl.gl_pathv[k]) != 0) {
          globfree(&gl);
          return -1;
        }
      globfree(&gl);
    }
  }
  return 0;
}

Config* config_parse(int argc, char** argv) {
  Config* config;
  size_t input_capacity = 0;
  size_t include_capacity = 0;
  int no_more_options = 0;
  int i;

  config = (Config*)calloc(1, sizeof *config);
  if (!config)
    return NULL;
  config->mode = CONFIG_MODE_COMPILE;
  if (seed_system_paths(config) != 0) {
    config_release(config);
    return NULL;
  }

  for (i = 1; i < argc; i++) {
    const char* arg = argv[i];
    const struct opt* option;
    const char* optarg = NULL;
    int short_option;

    if (strcmp(arg, "-") == 0) {
      /* stdin is not a supported input */
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (no_more_options || arg[0] != '-') {
      if (push_input(config, &input_capacity, arg) != 0) {
        config_release(config);
        return NULL;
      }
      continue;
    }

    if (strcmp(arg, "--") == 0) {
      no_more_options = 1;
      continue;
    }

    short_option = arg[1] != '-';
    option = short_option ? find_short(arg) : find_long(arg);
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
      optarg = argv[++i];
    }

    if (!option->implemented) {
      config->status = CONFIG_UNIMPLEMENTED;
      config->error_opt = option->name;
      return config;
    }

    if (strcmp(option->name, "--help") == 0) {
      config->status = CONFIG_HELP;
      return config;
    }
    if (strcmp(option->name, "--version") == 0) {
      config->status = CONFIG_VERSION;
      return config;
    }
    if (strcmp(option->name, "-I") == 0) {
      size_t cap = include_capacity;
      size_t count = config->include_count;
      if (push_string(&config->include_paths, &config->include_count, &cap,
            optarg) != 0) {
        config_release(config);
        return NULL;
      }
      include_capacity = cap;
      (void)count;
      continue;
    }
    if (strcmp(option->name, "-o") == 0) {
      char* copy = (char*)malloc(strlen(optarg) + 1);
      if (!copy) {
        config_release(config);
        return NULL;
      }
      strcpy(copy, optarg);
      free(config->output);
      config->output = copy;
      continue;
    }
    if (strcmp(option->name, "-S") == 0) {
      config->mode = CONFIG_MODE_ASSEMBLY;
      continue;
    }
    if (strcmp(option->name, "-c") == 0) {
      config->mode = CONFIG_MODE_OBJECT;
      continue;
    }
    if (strcmp(option->name, "-E") == 0) {
      config->mode = CONFIG_MODE_PREPROCESS;
      continue;
    }
    if (strcmp(option->name, "--dump-ir") == 0) {
      config->mode = CONFIG_MODE_DUMP_IR;
      config->dump_ir = 1;
      continue;
    }
    if (strcmp(option->name, "--keep-temps") == 0) {
      config->keep_temps = 1;
      continue;
    }
  }

  if (config->mode == CONFIG_MODE_COMPILE && config->output)
    config->mode = CONFIG_MODE_LINK;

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
  for (i = 0; i < config->include_count; i++)
    free(config->include_paths[i]);
  free(config->include_paths);
  for (i = 0; i < config->system_include_count; i++)
    free(config->system_include_paths[i]);
  free(config->system_include_paths);
  free(config->output);
  free(config);
}

void config_usage(FILE* out) {
  fputs("usage: qcc <source-file>\n", out);
}
