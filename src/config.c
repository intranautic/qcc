#include <glob.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "qcc/config.h"

enum option_id {
  OPT_HELP, OPT_VERSION, OPT_DUMP_IR, OPT_KEEP_TEMPS, OPT_OBJECT,
  OPT_ASSEMBLY, OPT_PREPROCESS, OPT_INCLUDE, OPT_OUTPUT
};

static const struct opt {
  enum option_id id;
  const char* name;
  const char* alias;
  const char* argument;
  const char* description;
} OPTIONS[] = {
  {OPT_HELP, "--help", "-h", NULL, "Show this help and exit"},
  {OPT_VERSION, "--version", NULL, NULL, "Print the compiler version and exit"},
  {OPT_DUMP_IR, "--dump-ir", NULL, NULL, "Dump intermediate representation"},
  {OPT_KEEP_TEMPS, "--keep-temps", NULL, NULL, "Keep temporary files"},
  {OPT_OBJECT, "-c", NULL, NULL, "Produce an object file without linking"},
  {OPT_ASSEMBLY, "-S", NULL, NULL, "Stop after generating assembly"},
  {OPT_PREPROCESS, "-E", NULL, NULL, "Stop after preprocessing"},
  {OPT_INCLUDE, "-I", NULL, "DIR", "Add DIR to the include search path"},
  {OPT_OUTPUT, "-o", NULL, "FILE", "Write output to FILE (default mode links)"},
};

static const struct opt* find_option(const char* arg) {
  for (size_t i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++) {
    const struct opt* opt = &OPTIONS[i];
    if (!strcmp(arg, opt->name) || (opt->alias && !strcmp(arg, opt->alias)))
      return opt;
  }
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

    option = find_option(arg);
    if (!option) {
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (option->argument) {
      /* the argument is consumed verbatim, never inspected */
      if (i + 1 >= argc) {
        config->status = CONFIG_USAGE_ERROR;
        return config;
      }
      optarg = argv[++i];
    }

    switch (option->id) {
    case OPT_HELP:
      config->status = CONFIG_HELP;
      return config;
    case OPT_VERSION:
      config->status = CONFIG_VERSION;
      return config;
    case OPT_INCLUDE:
      if (push_include(config, &include_capacity, optarg) != 0) {
        config_release(config);
        return NULL;
      }
      break;
    case OPT_OUTPUT: {
      char* copy = (char*)malloc(strlen(optarg) + 1);
      if (!copy) {
        config_release(config);
        return NULL;
      }
      strcpy(copy, optarg);
      free(config->output);
      config->output = copy;
      break;
    }
    case OPT_ASSEMBLY:
      config->mode = CONFIG_MODE_ASSEMBLY;
      break;
    case OPT_OBJECT:
      config->mode = CONFIG_MODE_OBJECT;
      break;
    case OPT_PREPROCESS:
      config->mode = CONFIG_MODE_PREPROCESS;
      break;
    case OPT_DUMP_IR:
      config->mode = CONFIG_MODE_DUMP_IR;
      config->dump_ir = 1;
      break;
    case OPT_KEEP_TEMPS:
      config->keep_temps = 1;
      break;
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
  fputs("usage: qcc [options] <source-file> ...\n", out);
}

void config_help(FILE* out) {
  config_usage(out);
  fputs("Without a mode or -o, qcc dumps the syntax tree.\n\nOptions:\n", out);
  for (size_t i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++) {
    const struct opt* opt = &OPTIONS[i];
    int width = fprintf(out, "  %s%s%s%s%s",
      opt->alias ? opt->alias : "", opt->alias ? ", " : "", opt->name,
      opt->argument ? " " : "", opt->argument ? opt->argument : "");
    fprintf(out, "%*s%s\n", width < 18 ? 18 - width : 1, "", opt->description);
  }
  fputs("  --              Treat remaining arguments as input files\n", out);
}
