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
#ifdef _WIN32
    /* Native Windows seeding adds SDK paths when installed; never POSIX. */
    for (size_t i = 0; i < config->system_include_count; i++)
      assert(config->system_include_paths[i][0] != '/');
#else
    assert(config->system_include_paths != NULL);
    assert(config->system_include_count >= 1);
#endif
    assert(config->output == NULL);
    assert(config->dump_ir == 0);
    assert(config->keep_temps == 0);
    config_release(config);
  }

  /* --target selects the native backend target (borrowed argv text) */
  {
    char* argv[] = {(char*)"qcc", "--target=amd64_win", (char*)"a.c"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_OK);
    assert(config_windows_target(config) == 1);
    assert(strcmp(config->target_name, "amd64_win") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", "--target", "amd64_sysv", (char*)"a.c"};
    Config* config = parse(argv, 4);

    assert(config->status == CONFIG_OK);
    assert(config_windows_target(config) == 0);
    assert(strcmp(config->target_name, "amd64_sysv") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", "--target=arm64", (char*)"a.c"};
    Config* config = parse(argv, 3);

    assert(config->status == CONFIG_USAGE_ERROR);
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

  /* an empty command line requests the short help dialog */
  {
    char* argv[] = {(char*)"qcc"};
    Config* config = parse(argv, 1);

    assert(config->status == CONFIG_HELP_SHORT);
    config_release(config);
  }

  /* "--" alone leaves no inputs */
  {
    char* argv[] = {(char*)"qcc", (char*)"--"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* --help and -h request separate help dialogs */
  {
    char* argv[] = {(char*)"qcc", (char*)"--help"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_HELP);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-h"};
    Config* config = parse(argv, 2);

    assert(config->status == CONFIG_HELP_SHORT);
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

    assert(config->status == CONFIG_HELP_SHORT);
    config_release(config);
  }

  /* -j selects process-level parallel compilation jobs */
  {
    char* argv[] = {(char*)"qcc", (char*)"-j", (char*)"8", (char*)"a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_OK);
    assert(config->jobs == 8);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-j4", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->jobs == 4);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--jobs=3", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->jobs == 3);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-j", (char*)"0", (char*)"a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-j", (char*)"x", (char*)"a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_USAGE_ERROR);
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
    assert(config->status == CONFIG_UNIMPLEMENTED);
    assert(config->error_opt != NULL);
    assert(strstr(config->error_opt, "-S") != NULL);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-O2", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->host == 0);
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
    char* argv[] = {"qcc", "--dump-ir", "--trace-passes", "a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_DUMP_IR && !config->verbose);
    assert(config->trace_passes == 1);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"--dump-ir", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->mode == CONFIG_MODE_DUMP_IR);
    assert(config->dump_ir == 1);
    assert(config->trace_passes == 0);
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

  /* -l libraries and -L search paths keep command-line order */
  {
    char* argv[] = {(char*)"qcc", (char*)"-lfoo", (char*)"a.c",
                    (char*)"-l", (char*)"bar", (char*)"b.c", (char*)"-lm",
                    (char*)"-L", (char*)"libdir", (char*)"-L/tmp/lib"};
    Config* config = parse(argv, 10);
    assert(config->status == CONFIG_OK);
    assert(config->input_count == 2);
    assert(config->ld_count == 7);
    assert(strcmp(config->ld_args[0].value, "-lfoo") == 0);
    assert(config->ld_args[0].before_input == 0);
    assert(strcmp(config->ld_args[1].value, "-l") == 0);
    assert(strcmp(config->ld_args[2].value, "bar") == 0);
    assert(config->ld_args[1].before_input == 1);
    assert(config->ld_args[2].before_input == 1);
    assert(strcmp(config->ld_args[3].value, "-lm") == 0);
    assert(config->ld_args[3].before_input == 2);
    assert(strcmp(config->ld_args[4].value, "-L") == 0);
    assert(strcmp(config->ld_args[5].value, "libdir") == 0);
    assert(strcmp(config->ld_args[6].value, "-L/tmp/lib") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-l"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c", (char*)"-L"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* preprocessor macro definitions and forced includes */
  {
    char* argv[] = {(char*)"qcc", (char*)"-DFOO=2", (char*)"-D", (char*)"BAR",
                    (char*)"-UBAZ", (char*)"-include", (char*)"pre.h",
                    (char*)"-imacrosmacros.h", (char*)"a.c"};
    Config* config = parse(argv, 9);
    assert(config->status == CONFIG_OK);
    assert(config->input_count == 1);
    assert(config->pp_directive_count == 3);
    assert(strstr(config->pp_directives[0], "#define FOO 2") != NULL);
    assert(strstr(config->pp_directives[1], "#define BAR 1") != NULL);
    assert(strstr(config->pp_directives[2], "#undef BAZ") != NULL);
    assert(config->forced_include_count == 2);
    assert(strcmp(config->forced_includes[0].path, "pre.h") == 0);
    assert(config->forced_includes[0].macros_only == 0);
    assert(strcmp(config->forced_includes[1].path, "macros.h") == 0);
    assert(config->forced_includes[1].macros_only == 1);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-D", (char*)"=bad", (char*)"a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }
  {
    /* A newline ends a GCC command-line macro value; it must not inject a
       preprocessor directive into the synthetic command-line stream. */
    char* argv[] = {(char*)"qcc", (char*)"-DINJECT=1\n#error injected",
                    (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK);
    assert(config->pp_directive_count == 1);
    assert(strcmp(config->pp_directives[0],
                  "#undef INJECT\n#define INJECT 1\n") == 0);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-D", (char*)"a.c"};
    Config* config = parse(argv, 3);
    /* a.c is consumed as the macro argument, leaving no input */
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* include search path options */
  {
    char* argv[] = {(char*)"qcc", (char*)"-iquote", (char*)"qinc",
                    (char*)"-isystemisys", (char*)"-idirafter", (char*)"after",
                    (char*)"-nostdinc", (char*)"a.c"};
    Config* config = parse(argv, 8);
    assert(config->status == CONFIG_OK);
    assert(config->quote_count == 1);
    assert(strcmp(config->quote_paths[0], "qinc") == 0);
    assert(config->isystem_count == 1);
    assert(strcmp(config->isystem_paths[0], "isys") == 0);
    assert(config->idirafter_count == 1);
    assert(strcmp(config->idirafter_paths[0], "after") == 0);
    assert(config->no_std_inc == 1);
    config_release(config);
  }

  /* common linker flags are forwarded in order */
  {
    char* argv[] = {(char*)"qcc", (char*)"-static", (char*)"a.c",
                    (char*)"-rdynamic", (char*)"-nostdlib"};
    Config* config = parse(argv, 5);
    assert(config->status == CONFIG_OK);
    assert(config->ld_count == 3);
    assert(strcmp(config->ld_args[0].value, "-static") == 0);
    assert(config->ld_args[0].before_input == 0);
    assert(strcmp(config->ld_args[1].value, "-rdynamic") == 0);
    assert(config->ld_args[1].before_input == 1);
    assert(strcmp(config->ld_args[2].value, "-nostdlib") == 0);
    assert(config->ld_args[2].before_input == 1);
    config_release(config);
  }

  /* diagnostic rendering defaults and command-line control */
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c"};
    Config* config = parse(argv, 2);
    assert(config->status == CONFIG_OK);
    assert(config->diagnostics_show_caret == 1);
    assert(config->diagnostics_color == CONFIG_DIAG_COLOR_AUTO);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fno-diagnostics-show-caret",
                    (char*)"-fdiagnostics-color=always", (char*)"a.c"};
    Config* config = parse(argv, 4);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->diagnostics_show_caret == 0);
    assert(config->diagnostics_color == CONFIG_DIAG_COLOR_ALWAYS);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fdiagnostics-color=never",
                    (char*)"-fdiagnostics-show-caret", (char*)"-fcolor-diagnostics",
                    (char*)"a.c"};
    Config* config = parse(argv, 5);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->diagnostics_show_caret == 1);
    assert(config->diagnostics_color == CONFIG_DIAG_COLOR_ALWAYS);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fno-diagnostics-color", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->diagnostics_color == CONFIG_DIAG_COLOR_NEVER);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fdiagnostics-color=sometimes",
                    (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_USAGE_ERROR);
    config_release(config);
  }

  /* stack-protector options stay in the native driver */
  {
    char* argv[] = {(char*)"qcc", (char*)"-fstack-protector", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->stack_protector == CONFIG_SSP_BASIC);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fstack-protector-all", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->stack_protector == CONFIG_SSP_ALL);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"-fno-stack-protector", (char*)"a.c"};
    Config* config = parse(argv, 3);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->stack_protector == CONFIG_SSP_NONE);
    config_release(config);
  }
  {
    char* argv[] = {(char*)"qcc", (char*)"a.c"};
    Config* config = parse(argv, 2);
    assert(config->status == CONFIG_OK && !config->host);
    assert(config->stack_protector == CONFIG_SSP_STRONG);
    config_release(config);
  }

  /* releasing NULL is allowed */
  config_release(NULL);

  return 0;
}
