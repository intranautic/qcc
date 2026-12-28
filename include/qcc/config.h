#ifndef CONFIG_H_
#define CONFIG_H_

#include <stddef.h>
#include <stdio.h>

#define QCC_VERSION "0.1.0"

/* what the driver should do with a parsed command line */
typedef enum config_status {
  CONFIG_OK = 0, /* inputs are parsed and ready to compile */
  CONFIG_DUMP_VERSION,
  CONFIG_HELP,         /* --help requested */
  CONFIG_HELP_SHORT,   /* -h requested or no arguments */
  CONFIG_VERSION,      /* --version was requested */
  CONFIG_USAGE_ERROR,  /* usage problem, print config_usage on stderr */
  CONFIG_UNIMPLEMENTED /* recognized option rejected, see error_opt */
} ConfigStatus;

/* driver mode selected by command line options */
typedef enum config_mode {
  CONFIG_MODE_LINK = 0,   /* executable, defaults to a.out */
  CONFIG_MODE_DUMP_AST,   /* --dump-ast */
  CONFIG_MODE_SYNTAX,     /* -fsyntax-only */
  CONFIG_MODE_ASSEMBLY,   /* -S */
  CONFIG_MODE_OBJECT,     /* -c */
  CONFIG_MODE_PREPROCESS, /* -E */
  CONFIG_MODE_DUMP_IR     /* --dump-ir */
} ConfigMode;

typedef enum config_diag_color {
  CONFIG_DIAG_COLOR_AUTO = 0,
  CONFIG_DIAG_COLOR_ALWAYS,
  CONFIG_DIAG_COLOR_NEVER
} ConfigDiagColor;

typedef enum config_stack_protector {
  CONFIG_SSP_NONE = 0,
  CONFIG_SSP_BASIC,
  CONFIG_SSP_STRONG,
  CONFIG_SSP_ALL
} ConfigSsp;

typedef struct config Config;
struct config {
  ConfigStatus status;
  ConfigMode mode;
  /* -fdiagnostics-show-caret / -fdiagnostics-color */
  int diagnostics_show_caret;
  ConfigDiagColor diagnostics_color;
  /* owned copies of the input file names, in command line order */
  char **inputs;
  size_t input_count;
  /* static spelling of the rejected option, NULL unless status is
     CONFIG_UNIMPLEMENTED */
  const char *error_opt;
  /* ordered -I directories, owned */
  char **include_paths;
  size_t include_count;
  /* -iquote directories, owned */
  char **quote_paths;
  size_t quote_count;
  /* -isystem directories, owned */
  char **isystem_paths;
  size_t isystem_count;
  /* -idirafter directories, owned */
  char **idirafter_paths;
  size_t idirafter_count;
  /* default system directories, owned; seeded by config_parse */
  char **system_include_paths;
  size_t system_include_count;
  int no_std_inc;
  /* ordered command-line macro directives (#undef/#define lines) */
  char **pp_directives;
  size_t pp_directive_count;
  /* forced preinclude files; macros_only marks -imacros */
  struct forced_include {
    char *path;
    int macros_only;
  } *forced_includes;
  size_t forced_include_count;
  /* owned -o target, NULL when absent */
  char *output;
  /* --dump-ir flag (also reflected by mode) */
  int dump_ir;
  int trace_passes;
  int cff;
  /* --keep-temps */
  int keep_temps;
  int verbose, dry_run, timing, pass_exit_codes;
  int jobs; /* -j N: parallel translation-unit jobs (default 1) */
  ConfigSsp stack_protector;
  int host, host_query;
  const char *program_query;
  const char *prefix;
  /* --target value, borrowed from argv; NULL = host default amd64_sysv */
  const char *qbe_target;
  /* Borrowed argv entries, kept in command-line order for each phase. */
  char **as_args;
  struct link_arg {
    char *value;
    size_t before_input;
  } *ld_args;
  size_t as_count, ld_count;
  int *force_c;
};

/*
 * Parse a command line, skipping argv[0].  The parser performs no I/O and
 * never exits: every outcome is reported through status so the caller
 * decides what to print and how to exit.  Arguments are processed left to
 * right and the first decisive one wins.  "--" ends option parsing, "-"
 * (stdin without a language), an unknown option, an option missing its argument
 * and an empty input list are usage errors.  Recognized but unimplemented
 * options are reported as CONFIG_UNIMPLEMENTED.  Returns NULL only when memory
 * runs out.
 */
Config *config_parse(int argc, char **argv);

/* release a config and everything it owns; NULL is ignored */
void config_release(Config *config);

/* true when --target=amd64_win (Windows x86-64) was requested */
int config_windows_target(const Config *config);

/* print the usage line to out */
void config_usage(FILE *out);
void config_help(FILE *out);
void config_help_short(FILE *out);

#endif // CONFIG_H_
