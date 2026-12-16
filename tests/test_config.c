#include <assert.h>
#include <string.h>

#include "qcc/config.h"

/* parse argv, insisting that ordinary command lines never run out of memory */
static Config* parse(char** argv, int argc) {
  Config* config = config_parse(argc, argv);

  assert(config != NULL);
  return config;
}

int main(void) {
  /* Operand flags consume their argument even when it looks like an option. */
  {
    char* argv[] = {"qcc", "-Xassembler", "-v", "-Wl,--start-group", "a.o",
                    "-Xlinker", "--end-group", "-x", "c", "b.o"};
    Config* config = parse(argv, 10);
    assert(config->status == CONFIG_OK && !config->verbose && !config->host);
    assert(config->as_count == 2 && config->ld_count == 3);
    assert(config->ld_args[0].before_input == 0);
    assert(config->ld_args[2].before_input == 1);
    assert(!config->force_c[0] && config->force_c[1]);
    config_release(config);
  }
  {
    char* missing[] = {"-B", "-Xassembler", "-Xlinker", "-Xpreprocessor",
                       "-std=", "-save-temps=", "-specs=", "--sysroot=", "-Wl,"};
    for (size_t i = 0; i < sizeof missing / sizeof missing[0]; i++) {
      char* argv[] = {"qcc", "a.c", missing[i]};
      Config* config = parse(argv, 3);
      assert(config->status == CONFIG_USAGE_ERROR);
      config_release(config);
    }
  }

  /* a single input file parses cleanly */
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_LINK);
    assert(config->input_count == 1);
    assert(strcmp(config->inputs[0], "a.c") == 0);
    assert(config->inputs[0] != argv[1]); /* the config owns a copy */
    assert(config->error_opt == NULL);
    assert(config->include_paths == NULL);
    assert(config->include_count == 0);
    assert(config->system_include_paths != NULL);
    assert(config->system_include_count >= 1);
    assert(config->output == NULL);
    assert(config->dump_ir == 0);
    assert(config->keep_temps == 0);
    config_release(config);
  }

  /* several inputs keep their command line order */
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"b.c", (char*)"c.c"};
    Config* config = parse(argv, 4);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 3);
    assert(strcmp(config->inputs[0], "a.c") == 0);
    assert(strcmp(config->inputs[1], "b.c") == 0);
    assert(strcmp(config->inputs[2], "c.c") == 0);
    config_release(config);
  }

  /* repeated inputs are kept, not deduplicated */
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"a.c"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 2);
    assert(strcmp(config->inputs[0], "a.c") == 0);
    assert(strcmp(config->inputs[1], "a.c") == 0);
    config_release(config);
  }

  /* an empty command line is a usage error */
  {
    char* argv[] = {(char*)"qcc"};
    Config* config = parse(argv, 1);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* "--" alone leaves no inputs */
  {
    char* argv[] = {(char*)"qcc", (char*)"--"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* --help and -h request help */
  {
    char* argv[] = {(char*)"qcc", (char*)"--help"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_HELP);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-h"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_HELP);
    config_release(config);
  }

  /* --version requests the version line */
  {
    char* argv[] = {(char*)"qcc", (char*)"--version"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_VERSION);
    config_release(config);
  }

  /* the first decisive argument wins */
  {
    char* argv[] = {(char*)"qcc", (char*)"--help", (char*)"--version"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_HELP);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--version", (char*)"-h"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_VERSION);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--version", (char*)"a.c"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_VERSION);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-x", (char*)"--help"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-h"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_HELP);
    config_release(config);
  }

  /* after "--" every argument is an input file name */
  {
    char* argv[] = {(char*)"qcc", (char*)"--", (char*)"-x.c"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 1);
    assert(strcmp(config->inputs[0], "-x.c") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--", (char*)"--help"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 1);
    assert(strcmp(config->inputs[0], "--help") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--", (char*)"-"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"--",
                    (char*)"b.c",     (char*)"-c"};
    Config* config = parse(argv, 5);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 3);
    assert(strcmp(config->inputs[0], "a.c") == 0);
    assert(strcmp(config->inputs[1], "b.c") == 0);
    assert(strcmp(config->inputs[2], "-c") == 0);
    config_release(config);
  }

  /* unknown options are usage errors */
  {
    char* argv[] = {(char*)"qcc", (char*)"-x"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    assert(config->error_opt == NULL);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--bogus"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-ch"}; /* no clusters */
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--help=x"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    /* inputs seen before the bad option are still owned and released */
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-x"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
    assert(config->input_count == 1);
    config_release(config);
  }

  /* "-" (stdin) is a usage error, alone or after inputs */
  {
    char* argv[] = {(char*)"qcc", (char*)"-"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* an option missing its argument is a usage error */
  {
    char* argv[] = {(char*)"qcc", (char*)"-I"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-I"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* implemented mode options select their mode */
  {
    char* argv[] = {(char*)"qcc", (char*)"-c", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_OBJECT);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-S", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_ASSEMBLY);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-E", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_PREPROCESS);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--dump-ir", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_DUMP_IR);
    assert(config->dump_ir == 1);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_OBJECT);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-o", (char*)"prog"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_LINK);
    assert(config->output != NULL);
    assert(strcmp(config->output, "prog") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--keep-temps", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->keep_temps == 1);
    config_release(config);
  }

  /* -I is repeatable and accumulates in command-line order */
  {
    char* argv[] = {(char*)"qcc", (char*)"-I", (char*)"one",
                    (char*)"-I", (char*)"two", (char*)"a.c"};
    Config* config = parse(argv, 6);
    assert(config->status == CONFIG_OK);
    assert(config->include_count == 2);
    assert(strcmp(config->include_paths[0], "one") == 0);
    assert(strcmp(config->include_paths[1], "two") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-I", (char*)"--help"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-o"};
    Config* config = parse(argv, 2);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* an empty argument is an input like any other */
  {
    char* argv[] = {(char*)"qcc", (char*)""};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_OK);
    assert(config->input_count == 1);
    assert(strcmp(config->inputs[0], "") == 0);
    config_release(config);
  }

  /* -pthread is accepted and forwarded to the link command */
  {
    char* argv[] = {(char*)"qcc", (char*)"-pthread", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->input_count == 1);
    assert(config->ld_count == 1);
    assert(strcmp(config->ld_args[0].value, "-pthread") == 0);
    assert(config->ld_args[0].before_input == 0);
    config_release(config);
  }

  /* releasing NULL is allowed */
  config_release(NULL);

  return 0;
}
