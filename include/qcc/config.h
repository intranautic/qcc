#ifndef CONFIG_H_
#define CONFIG_H_

#include <stddef.h>
#include <stdio.h>

#define QCC_VERSION "0.1.0"

/* what the driver should do with a parsed command line */
typedef enum config_status {
  CONFIG_OK = 0,       /* inputs are parsed and ready to compile */
  CONFIG_HELP,         /* --help or -h was requested */
  CONFIG_VERSION,      /* --version was requested */
  CONFIG_USAGE_ERROR,  /* usage problem, print config_usage on stderr */
  CONFIG_UNIMPLEMENTED /* recognized option rejected, see error_opt */
} ConfigStatus;

/* driver mode selected by command line options */
typedef enum config_mode {
  CONFIG_MODE_COMPILE = 0, /* no mode flag and no -o: AST dump */
  CONFIG_MODE_LINK,        /* -o FILE without a stop mode: executable */
  CONFIG_MODE_ASSEMBLY,    /* -S */
  CONFIG_MODE_OBJECT,      /* -c */
  CONFIG_MODE_PREPROCESS,  /* -E */
  CONFIG_MODE_DUMP_IR      /* --dump-ir */
} ConfigMode;

typedef struct config Config;
struct config {
  ConfigStatus status;
  ConfigMode mode;
  /* owned copies of the input file names, in command line order */
  char** inputs;
  size_t input_count;
  /* static spelling of the rejected option, NULL unless status is
     CONFIG_UNIMPLEMENTED */
  const char* error_opt;
  /* ordered -I directories, owned */
  char** include_paths;
  size_t include_count;
  /* default system directories, owned; seeded by config_parse */
  char** system_include_paths;
  size_t system_include_count;
  /* owned -o target, NULL when absent */
  char* output;
  /* --dump-ir flag (also reflected by mode) */
  int dump_ir;
  /* --keep-temps */
  int keep_temps;
};

/*
 * Parse a command line, skipping argv[0].  The parser performs no I/O and
 * never exits: every outcome is reported through status so the caller
 * decides what to print and how to exit.  Arguments are processed left to
 * right and the first decisive one wins.  "--" ends option parsing, "-"
 * (stdin), an unknown option, an option missing its argument and an empty
 * input list are usage errors.  Recognized but unimplemented options are
 * reported as CONFIG_UNIMPLEMENTED.  Returns NULL only when memory runs
 * out.
 */
Config* config_parse(int argc, char** argv);

/* release a config and everything it owns; NULL is ignored */
void config_release(Config* config);

/* print the usage line to out */
void config_usage(FILE* out);
void config_help(FILE* out);

#endif // CONFIG_H_
