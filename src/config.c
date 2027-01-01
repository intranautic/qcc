#include <ctype.h>
#ifndef _WIN32
#include <glob.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#else
#include <windows.h>
#endif

#include "qcc/config.h"
#include "qcc/win_compat.h"

enum option_id {
  OPT_HELP_SHORT,
  OPT_HELP,
  OPT_JOBS,
  OPT_SSP,
  OPT_SSP_STRONG,
  OPT_SSP_ALL,
  OPT_NO_SSP,
  OPT_VERSION,
  OPT_DUMP_IR,
  OPT_TRACE_PASSES,
  OPT_CFF,
  OPT_KEEP_TEMPS,
  OPT_OBJECT,
  OPT_ASSEMBLY,
  OPT_PREPROCESS,
  OPT_INCLUDE,
  OPT_OUTPUT,
  OPT_TIME,
  OPT_PASS,
  OPT_DRY,
  OPT_DUMP_VERSION,
  OPT_AST,
  OPT_SYNTAX,
  OPT_VERBOSE,
  OPT_SAVE_TEMPS,
  OPT_NO_LINEMARKERS,
  OPT_NO_WARNINGS,
  OPT_TARGET
};

static const struct opt {
  enum option_id id;
  const char *name;
  const char *alias;
  const char *argument;
  const char *description;
} OPTIONS[] = {
    {OPT_HELP_SHORT, "-h", NULL, NULL, "Show short help and exit"},
    {OPT_HELP, "--help", NULL, NULL, "Show all options and exit"},
    {OPT_JOBS, "--jobs", "-j", "N",
     "Compile up to N translation units in parallel"},
    {OPT_SSP, "-fstack-protector", NULL, NULL,
     "Protect eligible functions with a stack canary"},
    {OPT_SSP_STRONG, "-fstack-protector-strong", NULL, NULL,
     "Protect functions with stack objects with a canary"},
    {OPT_SSP_ALL, "-fstack-protector-all", NULL, NULL,
     "Protect every function with a stack canary"},
    {OPT_NO_SSP, "-fno-stack-protector", NULL, NULL,
     "Disable stack canary checks"},
    {OPT_VERSION, "--version", NULL, NULL,
     "Print the compiler version and exit"},
    {OPT_TIME, "-time", NULL, NULL, "Time each subprocess"},
    {OPT_PASS, "-pass-exit-codes", NULL, NULL,
     "Return the highest failing phase status"},
    {OPT_DRY, "-###", NULL, NULL,
     "Quote and print commands without running them"},
    {OPT_DUMP_VERSION, "-dumpversion", NULL, NULL,
     "Print the QCC version number"},
    {OPT_AST, "--dump-ast", NULL, NULL, "Print the checked syntax tree"},
    {OPT_SYNTAX, "-fsyntax-only", NULL, NULL,
     "Check syntax and types without emitting code"},
    {OPT_VERBOSE, "-v", NULL, NULL,
     "Print version and tool commands to stderr"},
    {OPT_SAVE_TEMPS, "-save-temps", NULL, NULL,
     "Keep and report intermediate files"},
    {OPT_DUMP_IR, "--dump-ir", NULL, NULL, "Dump intermediate representation"},
    {OPT_TRACE_PASSES, "--trace-passes", NULL, NULL,
     "Trace IR optimization passes to stderr"},
    {OPT_CFF, "--cff", NULL, NULL,
     "Apply control-flow flattening"},
    {OPT_TARGET, "--target", NULL, "TARGET",
     "Backend target: amd64_sysv or amd64_win (default: host)"},
    {OPT_KEEP_TEMPS, "--keep-temps", NULL, NULL, "Keep temporary files"},
    {OPT_OBJECT, "-c", NULL, NULL, "Produce an object file without linking"},
    {OPT_ASSEMBLY, "-S", NULL, NULL,
     "Unsupported: the native backend emits object files directly"},
    {OPT_PREPROCESS, "-E", NULL, NULL, "Stop after preprocessing"},
    {OPT_INCLUDE, "-I", NULL, "DIR", "Add DIR to the include search path"},
    {OPT_OUTPUT, "-o", NULL, "FILE",
     "Write output to FILE (default mode links)"},
    {OPT_NO_LINEMARKERS, "-P", NULL, NULL, "Inhibit linemarkers in -E output"},
    {OPT_NO_WARNINGS, "-w", NULL, NULL, "Inhibit all warning messages"},
};

static const struct opt *find_option(const char *arg) {
  for (size_t i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++) {
    const struct opt *opt = &OPTIONS[i];
    if (!strcmp(arg, opt->name) || (opt->alias && !strcmp(arg, opt->alias)))
      return opt;
  }
  return NULL;
}

static int push_owned_string(char ***list, size_t *count, size_t *capacity,
                             char *text) {
  if (*count == *capacity) {
    size_t next = *capacity ? *capacity * 2 : 4;
    char **grown = (char **)realloc(*list, next * sizeof *grown);

    if (!grown)
      return -1;
    *list = grown;
    *capacity = next;
  }
  (*list)[(*count)++] = text;
  return 0;
}

static int push_string(char ***list, size_t *count, size_t *capacity,
                       const char *text) {
  size_t length = strlen(text) + 1;
  char *copy = (char *)malloc(length);

  if (!copy)
    return -1;
  memcpy(copy, text, length);
  if (push_owned_string(list, count, capacity, copy) != 0) {
    free(copy);
    return -1;
  }
  return 0;
}

static int push_input(Config *config, size_t *capacity, const char *file) {
  return push_string(&config->inputs, &config->input_count, capacity, file);
}

static int push_include(Config *config, size_t *capacity, const char *dir) {
  return push_string(&config->include_paths, &config->include_count, capacity,
                     dir);
}

static int valid_macro_ident(const char *text, size_t len) {
  if (!text || len == 0)
    return 0;
  if (!(isalpha((unsigned char)text[0]) || text[0] == '_'))
    return 0;
  for (size_t i = 1; i < len; i++) {
    unsigned char c = (unsigned char)text[i];
    if (!(isalnum(c) || c == '_'))
      return 0;
  }
  return 1;
}

static int push_macro_directive(Config *config, size_t *capacity,
                                const char *value, int undef) {
  const char *eq = !undef ? strchr(value, '=') : NULL;
  size_t name_len = eq ? (size_t)(eq - value) : strlen(value);
  size_t base_len = name_len;
  size_t val_len = 1;
  size_t need;
  char *line;

  if (eq) {
    /* GCC ends a -D replacement at the first newline; keeping the rest
       would let a value inject another preprocessor directive. */
    const char *val = eq + 1;
    val_len = 0;
    while (val[val_len] && val[val_len] != '\n' && val[val_len] != '\r')
      val_len++;
  }
  for (size_t i = 0; i < name_len; i++) {
    if (value[i] == '(') {
      base_len = i;
      break;
    }
  }
  if (!valid_macro_ident(value, base_len)) {
    config->status = CONFIG_USAGE_ERROR;
    return -1;
  }
  need = 40 + base_len + name_len + val_len;
  line = (char *)malloc(need);
  if (!line)
    return -1;
  if (undef) {
    snprintf(line, need, "#undef %.*s\n", (int)base_len, value);
  } else if (eq) {
    snprintf(line, need, "#undef %.*s\n#define %.*s %.*s\n", (int)base_len,
             value, (int)name_len, value, (int)val_len, eq + 1);
  } else {
    snprintf(line, need, "#undef %.*s\n#define %.*s 1\n", (int)base_len, value,
             (int)name_len, value);
  }
  if (push_owned_string(&config->pp_directives, &config->pp_directive_count,
                        capacity, line) != 0) {
    free(line);
    return -1;
  }
  return 0;
}

static int push_forced_include(Config *config, size_t *capacity,
                               const char *path, int macros_only) {
  struct forced_include *grown;
  char *copy;
  if (config->forced_include_count == *capacity) {
    size_t next = *capacity ? *capacity * 2 : 4;
    grown = (struct forced_include *)realloc(config->forced_includes,
                                             next * sizeof *grown);
    if (!grown)
      return -1;
    config->forced_includes = grown;
    *capacity = next;
  }
  copy = (char *)malloc(strlen(path) + 1);
  if (!copy)
    return -1;
  strcpy(copy, path);
  config->forced_includes[config->forced_include_count++] =
      (struct forced_include){copy, macros_only};
  return 0;
}

static int path_equal(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b);
  while (la > 0 && (a[la - 1] == '\\' || a[la - 1] == '/'))
    la--;
  while (lb > 0 && (b[lb - 1] == '\\' || b[lb - 1] == '/'))
    lb--;
  if (la != lb)
    return 0;
  for (size_t i = 0; i < la; i++) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
#ifdef _WIN32
    if (ca == '/')
      ca = '\\';
    if (cb == '/')
      cb = '\\';
    if (ca >= 'A' && ca <= 'Z')
      ca = (unsigned char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z')
      cb = (unsigned char)(cb - 'A' + 'a');
#endif
    if (ca != cb)
      return 0;
  }
  return 1;
}

static int add_system_dir(Config *config, size_t *cap, const char *dir) {
#ifdef _WIN32
  DWORD attrs = GetFileAttributesA(dir);
  if (attrs == INVALID_FILE_ATTRIBUTES ||
      !(attrs & FILE_ATTRIBUTE_DIRECTORY))
    return 0;
#else
  struct stat st;

  if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
    return 0;
#endif
  for (size_t i = 0; i < config->system_include_count; i++)
    if (path_equal(config->system_include_paths[i], dir))
      return 0;
  return push_string(&config->system_include_paths,
                     &config->system_include_count, cap, dir);
}

#ifdef _WIN32
static int add_system_subdir(Config *config, size_t *cap, const char *root,
                             const char *subdir) {
  char path[2048];
  int n = snprintf(path, sizeof path, "%s\\%s", root, subdir);
  if (n < 0 || (size_t)n >= sizeof path)
    return 0;
  return add_system_dir(config, cap, path);
}

#define MAX_DISCOVERY_CANDIDATES 64
struct version_candidate {
  char version[128];
  char path[2048];
};
struct candidate_list {
  struct version_candidate items[MAX_DISCOVERY_CANDIDATES];
  size_t count;
};

static int path_is_dir(const char *path) {
  DWORD attrs = GetFileAttributesA(path);
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static int path_is_file(const char *path) {
  DWORD attrs = GetFileAttributesA(path);
  return attrs != INVALID_FILE_ATTRIBUTES &&
         !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static int path_join(char *out, size_t out_size, const char *base,
                     const char *leaf) {
  size_t n = strlen(base);
  while (n > 0 && (base[n - 1] == '\\' || base[n - 1] == '/'))
    n--;
  while (*leaf == '\\' || *leaf == '/')
    leaf++;
  int w = snprintf(out, out_size, "%.*s\\%s", (int)n, base, leaf);
  return (w < 0 || (size_t)w >= out_size) ? -1 : 0;
}

static void trim_path_copy(char *out, size_t out_size, const char *in) {
  while (*in == ' ' || *in == '\t' || *in == '"')
    in++;
  size_t len = strlen(in);
  while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t' ||
                     in[len - 1] == '\r' || in[len - 1] == '\n' ||
                     in[len - 1] == '"'))
    len--;
  if (len >= out_size)
    len = out_size - 1;
  memcpy(out, in, len);
  out[len] = '\0';
}

/* Compare dotted version directory names numerically so 10.0.28000.0
   outranks 10.0.26100.0 regardless of component width. */
static int version_compare(const char *a, const char *b) {
  while (*a && *b) {
    if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
      unsigned long va = 0, vb = 0;
      while (isdigit((unsigned char)*a)) {
        if (va < 100000000UL)
          va = va * 10 + (unsigned long)(*a - '0');
        a++;
      }
      while (isdigit((unsigned char)*b)) {
        if (vb < 100000000UL)
          vb = vb * 10 + (unsigned long)(*b - '0');
        b++;
      }
      if (va != vb)
        return va < vb ? -1 : 1;
    } else {
      unsigned char ca = (unsigned char)*a++;
      unsigned char cb = (unsigned char)*b++;
      if (ca >= 'a' && ca <= 'z')
        ca = (unsigned char)(ca - 'a' + 'A');
      if (cb >= 'a' && cb <= 'z')
        cb = (unsigned char)(cb - 'a' + 'A');
      if (ca != cb)
        return ca < cb ? -1 : 1;
    }
  }
  if (*a)
    return 1;
  if (*b)
    return -1;
  return 0;
}

static int candidate_compare_desc(const void *pa, const void *pb) {
  const struct version_candidate *a = (const struct version_candidate *)pa;
  const struct version_candidate *b = (const struct version_candidate *)pb;
  return -version_compare(a->version, b->version);
}

static void candidate_add(struct candidate_list *list, const char *version,
                          const char *path) {
  if (list->count >= MAX_DISCOVERY_CANDIDATES)
    return;
  if (strlen(version) >= sizeof list->items[0].version ||
      strlen(path) >= sizeof list->items[0].path)
    return;
  for (size_t i = 0; i < list->count; i++)
    if (path_equal(list->items[i].path, path))
      return;
  struct version_candidate *item = &list->items[list->count++];
  strcpy(item->version, version);
  strcpy(item->path, path);
}

static void collect_versioned_dirs(struct candidate_list *list,
                                   const char *versions_dir,
                                   const char *required_child) {
  char pattern[2048];
  if (path_join(pattern, sizeof pattern, versions_dir, "*") != 0)
    return;
  WIN32_FIND_DATAA entry;
  HANDLE handle = FindFirstFileA(pattern, &entry);
  if (handle == INVALID_HANDLE_VALUE)
    return;
  do {
    if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        !strcmp(entry.cFileName, ".") || !strcmp(entry.cFileName, ".."))
      continue;
    char full[2048];
    if (path_join(full, sizeof full, versions_dir, entry.cFileName) != 0)
      continue;
    if (required_child && *required_child) {
      char child[2048];
      if (path_join(child, sizeof child, full, required_child) != 0 ||
          !path_is_dir(child))
        continue;
    }
    candidate_add(list, entry.cFileName, full);
  } while (FindNextFileA(handle, &entry));
  FindClose(handle);
}

static int add_highest_subdir(Config *config, size_t *cap,
                              struct candidate_list *list,
                              const char *subdir) {
  if (list->count == 0)
    return 0;
  qsort(list->items, list->count, sizeof list->items[0],
        candidate_compare_desc);
  char path[2048];
  if (path_join(path, sizeof path, list->items[0].path, subdir) != 0)
    return 0;
  return add_system_dir(config, cap, path);
}

static void collect_clang_root(struct candidate_list *list,
                               const char *root) {
  static const char *const libdirs[] = {"lib\\clang", "lib64\\clang"};
  for (size_t i = 0; i < sizeof libdirs / sizeof libdirs[0]; i++) {
    char versions[2048];
    if (path_join(versions, sizeof versions, root, libdirs[i]) == 0)
      collect_versioned_dirs(list, versions, "include");
  }
}

static void collect_clang_exe(struct candidate_list *list, const char *exe) {
  char dir[2048];
  if (strlen(exe) >= sizeof dir)
    return;
  strcpy(dir, exe);
  char *slash = strrchr(dir, '\\');
  char *fslash = strrchr(dir, '/');
  if (fslash > slash)
    slash = fslash;
  if (!slash)
    return;
  *slash = '\0';
  collect_clang_root(list, dir);
  slash = strrchr(dir, '\\');
  fslash = strrchr(dir, '/');
  if (fslash > slash)
    slash = fslash;
  if (slash) {
    *slash = '\0';
    collect_clang_root(list, dir);
  }
}

static void scan_path_clang(struct candidate_list *list) {
  const char *path = getenv("PATH");
  if (!path || !*path)
    return;
  size_t len = strlen(path);
  char *copy = (char *)malloc(len + 1);
  if (!copy)
    return;
  memcpy(copy, path, len + 1);
  char *cursor = copy;
  while (cursor && *cursor) {
    char *sep = strchr(cursor, ';');
    if (sep)
      *sep = '\0';
    char dir[2048];
    trim_path_copy(dir, sizeof dir, cursor);
    if (*dir) {
      static const char *const names[] = {"clang.exe", "clang-cl.exe"};
      for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char exe[2048];
        if (path_join(exe, sizeof exe, dir, names[i]) == 0 &&
            path_is_file(exe))
          collect_clang_exe(list, exe);
      }
    }
    cursor = sep ? sep + 1 : NULL;
  }
  free(copy);
}

static int discover_clang_include(Config *config, size_t *cap) {
  const char *llvm = getenv("LLVM_INSTALL_DIR");
  if (llvm && *llvm) {
    char root[2048];
    trim_path_copy(root, sizeof root, llvm);
    if (*root) {
      struct candidate_list list = {0};
      collect_clang_root(&list, root);
      char parent[2048];
      if (strlen(root) < sizeof parent) {
        strcpy(parent, root);
        char *slash = strrchr(parent, '\\');
        char *fslash = strrchr(parent, '/');
        if (fslash > slash)
          slash = fslash;
        if (slash) {
          *slash = '\0';
          collect_clang_root(&list, parent);
        }
      }
      if (list.count != 0)
        return add_highest_subdir(config, cap, &list, "include");
    }
  }
  struct candidate_list list = {0};
  scan_path_clang(&list);
  return add_highest_subdir(config, cap, &list, "include");
}

static int add_include_env_dirs(Config *config, size_t *cap, int *found,
                                int *has_sdk) {
  *found = 0;
  *has_sdk = 0;
  const char *env = getenv("INCLUDE");
  if (!env || !*env)
    return 0;
  size_t len = strlen(env);
  char *copy = (char *)malloc(len + 1);
  if (!copy)
    return -1;
  memcpy(copy, env, len + 1);
  char *cursor = copy;
  while (cursor && *cursor) {
    char *sep = strchr(cursor, ';');
    if (sep)
      *sep = '\0';
    char dir[2048];
    trim_path_copy(dir, sizeof dir, cursor);
    if (*dir && path_is_dir(dir)) {
      size_t dl = strlen(dir);
      if (dl >= 5) {
        const char *tail = dir + dl - 5;
        if (path_equal(tail, "\\ucrt") || path_equal(tail, "/ucrt"))
          *has_sdk = 1;
      }
      if (add_system_dir(config, cap, dir) != 0) {
        free(copy);
        return -1;
      }
      (*found)++;
    }
    cursor = sep ? sep + 1 : NULL;
  }
  free(copy);
  return 0;
}

static void collect_vswhere_msvc(struct candidate_list *list) {
  const char *pf86 = getenv("ProgramFiles(x86)");
  const char *pf = getenv("ProgramFiles");
  char exe[2048];
  int have = 0;
  if (pf86 && *pf86 &&
      path_join(exe, sizeof exe, pf86,
                "Microsoft Visual Studio\\Installer\\vswhere.exe") == 0 &&
      path_is_file(exe))
    have = 1;
  else if (pf && *pf &&
           path_join(exe, sizeof exe, pf,
                     "Microsoft Visual Studio\\Installer\\vswhere.exe") == 0 &&
           path_is_file(exe))
    have = 1;
  if (!have)
    return;
  char command[4096];
  int n = snprintf(command, sizeof command,
                   "\"%s\" -latest -products * -property installationPath",
                   exe);
  if (n < 0 || (size_t)n >= sizeof command)
    return;
  FILE *pipe = _popen(command, "r");
  if (!pipe)
    return;
  char line[2048];
  if (fgets(line, sizeof line, pipe)) {
    char install[2048];
    trim_path_copy(install, sizeof install, line);
    if (*install && path_is_dir(install)) {
      char msvc_root[2048];
      if (path_join(msvc_root, sizeof msvc_root, install,
                    "VC\\Tools\\MSVC") == 0)
        collect_versioned_dirs(list, msvc_root, "include");
    }
  }
  _pclose(pipe);
}

static void scan_visual_studio_base(struct candidate_list *list,
                                    const char *base) {
  char pattern[2048];
  if (path_join(pattern, sizeof pattern, base, "*") != 0)
    return;
  WIN32_FIND_DATAA product;
  HANDLE products = FindFirstFileA(pattern, &product);
  if (products == INVALID_HANDLE_VALUE)
    return;
  do {
    if (!(product.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        !strcmp(product.cFileName, ".") || !strcmp(product.cFileName, ".."))
      continue;
    char product_path[2048];
    if (path_join(product_path, sizeof product_path, base,
                  product.cFileName) != 0)
      continue;
    char edition_pattern[2048];
    if (path_join(edition_pattern, sizeof edition_pattern, product_path, "*") !=
        0)
      continue;
    WIN32_FIND_DATAA edition;
    HANDLE editions = FindFirstFileA(edition_pattern, &edition);
    if (editions == INVALID_HANDLE_VALUE)
      continue;
    do {
      if (!(edition.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
          !strcmp(edition.cFileName, ".") || !strcmp(edition.cFileName, ".."))
        continue;
      char edition_path[2048];
      if (path_join(edition_path, sizeof edition_path, product_path,
                    edition.cFileName) != 0)
        continue;
      char msvc_root[2048];
      if (path_join(msvc_root, sizeof msvc_root, edition_path,
                    "VC\\Tools\\MSVC") == 0)
        collect_versioned_dirs(list, msvc_root, "include");
    } while (FindNextFileA(editions, &edition));
    FindClose(editions);
  } while (FindNextFileA(products, &product));
  FindClose(products);
}

static int discover_msvc_include(Config *config, size_t *cap,
                                 int *include_has_sdk) {
  int found = 0;
  if (add_include_env_dirs(config, cap, &found, include_has_sdk) != 0)
    return -1;
  if (found != 0)
    return 0;
  struct candidate_list list = {0};
  const char *vc = getenv("VCINSTALLDIR");
  if (vc && *vc) {
    char root[2048];
    trim_path_copy(root, sizeof root, vc);
    char msvc_root[2048];
    if (*root && path_join(msvc_root, sizeof msvc_root, root, "Tools\\MSVC") == 0)
      collect_versioned_dirs(&list, msvc_root, "include");
  }
  const char *vs = getenv("VSINSTALLDIR");
  if (vs && *vs) {
    char root[2048];
    trim_path_copy(root, sizeof root, vs);
    char msvc_root[2048];
    if (*root && path_join(msvc_root, sizeof msvc_root, root, "VC\\Tools\\MSVC") == 0)
      collect_versioned_dirs(&list, msvc_root, "include");
  }
  collect_vswhere_msvc(&list);
  const char *program_files[2] = {getenv("ProgramFiles"),
                                  getenv("ProgramFiles(x86)")};
  for (size_t i = 0; i < 2; i++) {
    if (!program_files[i] || !*program_files[i])
      continue;
    char base[2048];
    if (path_join(base, sizeof base, program_files[i],
                  "Microsoft Visual Studio") == 0)
      scan_visual_studio_base(&list, base);
  }
  return add_highest_subdir(config, cap, &list, "include");
}

static int add_sdk_version_dir(Config *config, size_t *cap,
                               const char *version_dir) {
  static const char *const subdirs[] = {"ucrt", "shared", "um"};
  for (size_t i = 0; i < sizeof subdirs / sizeof subdirs[0]; i++)
    if (add_system_subdir(config, cap, version_dir, subdirs[i]) != 0)
      return -1;
  return 1;
}

static int add_windows_sdk_from_root(Config *config, size_t *cap,
                                     const char *root) {
  char probe[2048];
  if (path_join(probe, sizeof probe, root, "ucrt") == 0 &&
      path_is_dir(probe))
    return add_sdk_version_dir(config, cap, root);
  const char *scan_root = root;
  char include_dir[2048];
  if (path_join(include_dir, sizeof include_dir, root, "Include") == 0 &&
      path_is_dir(include_dir))
    scan_root = include_dir;
  struct candidate_list list = {0};
  collect_versioned_dirs(&list, scan_root, "ucrt");
  if (list.count == 0)
    return 0;
  qsort(list.items, list.count, sizeof list.items[0], candidate_compare_desc);
  return add_sdk_version_dir(config, cap, list.items[0].path);
}

static int discover_windows_sdk(Config *config, size_t *cap) {
  const char *sdk_env = getenv("WindowsSdkDir");
  if (sdk_env && *sdk_env) {
    char root[2048];
    trim_path_copy(root, sizeof root, sdk_env);
    if (*root) {
      int r = add_windows_sdk_from_root(config, cap, root);
      if (r < 0)
        return -1;
      if (r > 0)
        return 0;
    }
  }
  const char *program_files[2] = {getenv("ProgramFiles(x86)"),
                                  getenv("ProgramFiles")};
  for (size_t i = 0; i < 2; i++) {
    if (!program_files[i] || !*program_files[i])
      continue;
    char root[2048];
    if (path_join(root, sizeof root, program_files[i], "Windows Kits\\10") !=
        0)
      continue;
    int r = add_windows_sdk_from_root(config, cap, root);
    if (r < 0)
      return -1;
    if (r > 0)
      return 0;
  }
  return 0;
}

static int discover_native_windows_dirs(Config *config, size_t *cap) {
  if (discover_clang_include(config, cap) != 0)
    return -1;
  int include_has_sdk = 0;
  if (discover_msvc_include(config, cap, &include_has_sdk) != 0)
    return -1;
  if (!include_has_sdk && discover_windows_sdk(config, cap) != 0)
    return -1;
  return 0;
}

/* Locate the GCC builtin include directories inside a Windows sysroot
   (normally a WSL distribution exposed as \\wsl.localhost\...). */
static int add_sysroot_gcc_dirs(Config *config, size_t *cap,
                                const char *root) {
  char pattern[2048];
  WIN32_FIND_DATAA arch;
  HANDLE arch_handle;
  int n = snprintf(pattern, sizeof pattern, "%s\\usr\\lib\\gcc\\*", root);
  if (n < 0 || (size_t)n >= sizeof pattern)
    return 0;
  arch_handle = FindFirstFileA(pattern, &arch);
  if (arch_handle == INVALID_HANDLE_VALUE)
    return 0;
  do {
    char arch_path[2048];
    char version_pattern[2048];
    WIN32_FIND_DATAA version;
    HANDLE version_handle;
    if (!(arch.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        !strcmp(arch.cFileName, ".") || !strcmp(arch.cFileName, ".."))
      continue;
    n = snprintf(arch_path, sizeof arch_path, "%s\\usr\\lib\\gcc\\%s", root,
                 arch.cFileName);
    if (n < 0 || (size_t)n >= sizeof arch_path)
      continue;
    n = snprintf(version_pattern, sizeof version_pattern, "%s\\*", arch_path);
    if (n < 0 || (size_t)n >= sizeof version_pattern)
      continue;
    version_handle = FindFirstFileA(version_pattern, &version);
    if (version_handle == INVALID_HANDLE_VALUE)
      continue;
    do {
      char version_path[2048];
      if (!(version.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
          !strcmp(version.cFileName, ".") || !strcmp(version.cFileName, ".."))
        continue;
      n = snprintf(version_path, sizeof version_path, "%s\\%s", arch_path,
                   version.cFileName);
      if (n < 0 || (size_t)n >= sizeof version_path)
        continue;
      if (add_system_subdir(config, cap, version_path, "include") != 0) {
        FindClose(version_handle);
        FindClose(arch_handle);
        return -1;
      }
      if (add_system_subdir(config, cap, version_path, "include-fixed") != 0) {
        FindClose(version_handle);
        FindClose(arch_handle);
        return -1;
      }
    } while (FindNextFileA(version_handle, &version));
    FindClose(version_handle);
  } while (FindNextFileA(arch_handle, &arch));
  FindClose(arch_handle);
  return 0;
}

static int add_sysroot_dirs(Config *config, size_t *cap, const char *root) {
  static const char *const subdirs[] = {
      "usr\\local\\include",
      "usr\\include",
      "usr\\include\\x86_64-linux-gnu",
  };
  for (size_t i = 0; i < sizeof subdirs / sizeof subdirs[0]; i++)
    if (add_system_subdir(config, cap, root, subdirs[i]) != 0)
      return -1;
  return add_sysroot_gcc_dirs(config, cap, root);
}

/* WSL gives Windows a Linux sysroot without installing a cross toolchain;
   `wslpath -w /` resolves the default distribution's UNC root. */
static int discover_wsl_sysroot(char *out, size_t out_size) {
  FILE *pipe = _popen("wsl.exe -e wslpath -w /", "r");
  if (!pipe)
    return 0;
  if (!fgets(out, (int)out_size, pipe)) {
    _pclose(pipe);
    return 0;
  }
  _pclose(pipe);
  size_t len = strlen(out);
  while (len > 0 &&
         (out[len - 1] == '\r' || out[len - 1] == '\n' ||
          out[len - 1] == ' ' || out[len - 1] == '\t'))
    out[--len] = '\0';
  while (len > 1 && (out[len - 1] == '\\' || out[len - 1] == '/'))
    out[--len] = '\0';
  return len > 0;
}

static int seed_windows_paths(Config *config) {
  size_t cap = 0;
  char root[1024];
  const char *env_root = getenv("QCC_SYSROOT");

  if (config_windows_target(config)) {
    if (env_root && *env_root) {
      char sysroot[1024];
      strncpy(sysroot, env_root, sizeof sysroot - 1);
      sysroot[sizeof sysroot - 1] = '\0';
      if (add_system_subdir(config, &cap, sysroot, "include") != 0)
        return -1;
      return add_sysroot_dirs(config, &cap, sysroot);
    }
    return discover_native_windows_dirs(config, &cap);
  }
  if (env_root && *env_root) {
    strncpy(root, env_root, sizeof root - 1);
    root[sizeof root - 1] = '\0';
  } else if (!discover_wsl_sysroot(root, sizeof root)) {
    return 0;
  }
  return add_sysroot_dirs(config, &cap, root);
}
#endif

static int seed_system_paths(Config *config) {
#ifdef _WIN32
  return seed_windows_paths(config);
#else
  static const char *const dirs[] = {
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
  static const char *const builtin_patterns[] = {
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
#endif
}

/* Driver options that need more than a single switch in the frontend.
 * '=' and ',' take joined values. ARG also accepts a separate operand. */
enum route {
  QUERY,
  HOST,
  ASSEMBLER,
  LINKER,
  BOTH,
  LANGUAGE,
  STANDARD,
  PREPROCESS
};
enum form { FLAG, JOINED, SEPARATE, ARG, ATTACHED };
static const struct driver_option {
  const char *name;
  enum form form;
  enum route route;
  const char *description;
} DRIVER_OPTIONS[] = {
    {"--target-help", FLAG, QUERY, "Display target and tool options"},
    {"--help=", JOINED, QUERY, "Filter GCC help by class or attribute"},
    {"-dumpspecs", FLAG, QUERY, "Print host toolchain specs"},
    {"-dumpmachine", FLAG, QUERY, "Print the target triplet"},
    {"-print-search-dirs", FLAG, QUERY, "List program and library paths"},
    {"-print-libgcc-file-name", FLAG, QUERY, "Locate libgcc"},
    {"-print-file-name=", JOINED, QUERY, "Locate a library"},
    {"-print-prog-name=", JOINED, QUERY, "Locate a compiler component"},
    {"-print-multiarch", FLAG, QUERY, "Print the multiarch triplet"},
    {"-print-multi-directory", FLAG, QUERY, "Print the multilib directory"},
    {"-print-multi-lib", FLAG, QUERY, "List multilib variants"},
    {"-print-multi-os-directory", FLAG, QUERY,
     "Print the OS library directory"},
    {"-print-sysroot", FLAG, QUERY, "Print the library sysroot"},
    {"-print-sysroot-headers-suffix", FLAG, QUERY,
     "Print the header sysroot suffix"},
    {"-Wa,", JOINED, ASSEMBLER, "Pass comma-separated assembler options"},
    {"-Xassembler", SEPARATE, ASSEMBLER, "Pass one assembler argument"},
    {"-l", ATTACHED, LINKER, "Link library (-lLIB or -l LIB)"},
    {"-L", ATTACHED, LINKER, "Add library search path (-LDIR or -L DIR)"},
    {"-D", ATTACHED, PREPROCESS, "Define macro (-DNAME[=VALUE])"},
    {"-U", ATTACHED, PREPROCESS, "Undefine macro (-UNAME)"},
    {"-include", ATTACHED, PREPROCESS, "Include FILE before the input"},
    {"-imacros", ATTACHED, PREPROCESS, "Process macros in FILE only"},
    {"-isystem", ATTACHED, PREPROCESS, "Add DIR to system include path"},
    {"-iquote", ATTACHED, PREPROCESS, "Add DIR to quoted include path"},
    {"-idirafter", ATTACHED, PREPROCESS, "Add DIR after system includes"},
    {"-nostdinc", FLAG, PREPROCESS, "Do not search standard include paths"},
    {"-Wl,", JOINED, LINKER, "Pass comma-separated linker options"},
    {"-Xlinker", SEPARATE, LINKER, "Pass one linker argument"},
    {"-pie", FLAG, LINKER, "Link a position-independent executable"},
    {"-shared", FLAG, LINKER, "Link a shared library"},
    {"-pthread", FLAG, LINKER, "Enable pthread support"},
    {"-static", FLAG, LINKER, "Link statically"},
    {"-static-pie", FLAG, LINKER, "Link a static PIE"},
    {"-rdynamic", FLAG, LINKER, "Export dynamic symbols"},
    {"-s", FLAG, LINKER, "Strip symbols"},
    {"-nostdlib", FLAG, LINKER, "Do not link standard libraries"},
    {"-nostartfiles", FLAG, LINKER, "Do not link startup files"},
    {"-nodefaultlibs", FLAG, LINKER, "Do not link default libraries"},
    {"-static-libgcc", FLAG, LINKER, "Link libgcc statically"},
    {"-shared-libgcc", FLAG, LINKER, "Link libgcc dynamically"},
    {"-no-canonical-prefixes", FLAG, BOTH, "Keep relative toolchain prefixes"},
    {"-std=", JOINED, STANDARD, "Select a language standard (native C99)"},
    {"-x", ARG, LANGUAGE, "Select c, c++, assembler or none"},
    {"-Wp,", JOINED, HOST, "Pass comma-separated preprocessor options"},
    {"-Xpreprocessor", SEPARATE, HOST, "Pass one preprocessor argument"},
    {"-foffload=", JOINED, HOST, "Select offloading targets"},
    {"-save-temps=", JOINED, HOST, "Preserve intermediates in cwd or obj"},
    {"-pipe", FLAG, HOST, "Pipe data between GCC stages"},
    {"-specs=", JOINED, HOST, "Load a specs file"},
    {"--sysroot=", JOINED, HOST, "Set header and library root"},
    {"-B", ARG, BOTH, "Add a toolchain search prefix"},
    {"--param", ARG, HOST, "Set a GCC parameter"},
};

enum preprocess_action {
  PP_NONE,
  PP_DEFINE,
  PP_UNDEF,
  PP_INCLUDE,
  PP_IMACROS,
  PP_ISYSTEM,
  PP_IQUOTE,
  PP_IDIRAFTER,
  PP_NOSTDINC
};

static enum preprocess_action preprocess_action_for(const char *name) {
  static const struct {
    const char *name;
    enum preprocess_action action;
  } actions[] = {
      {"-D", PP_DEFINE},
      {"-U", PP_UNDEF},
      {"-include", PP_INCLUDE},
      {"-imacros", PP_IMACROS},
      {"-isystem", PP_ISYSTEM},
      {"-iquote", PP_IQUOTE},
      {"-idirafter", PP_IDIRAFTER},
      {"-nostdinc", PP_NOSTDINC},
  };
  for (size_t i = 0; i < sizeof actions / sizeof actions[0]; i++)
    if (!strcmp(name, actions[i].name))
      return actions[i].action;
  return PP_NONE;
}

static int apply_preprocess_option(Config *config, const char *name,
                                   const char *value, size_t *pp_capacity,
                                   size_t *forced_capacity,
                                   size_t *isystem_capacity,
                                   size_t *quote_capacity,
                                   size_t *idirafter_capacity) {
  enum preprocess_action action = preprocess_action_for(name);
  switch (action) {
  case PP_DEFINE:
  case PP_UNDEF:
    return push_macro_directive(config, pp_capacity, value, action == PP_UNDEF);
  case PP_INCLUDE:
  case PP_IMACROS:
    return push_forced_include(config, forced_capacity, value,
                               action == PP_IMACROS);
  case PP_ISYSTEM:
    return push_string(&config->isystem_paths, &config->isystem_count,
                       isystem_capacity, value);
  case PP_IQUOTE:
    return push_string(&config->quote_paths, &config->quote_count,
                       quote_capacity, value);
  case PP_IDIRAFTER:
    return push_string(&config->idirafter_paths, &config->idirafter_count,
                       idirafter_capacity, value);
  case PP_NOSTDINC:
    config->no_std_inc = 1;
    return 0;
  case PP_NONE:
    break;
  }
  return 0;
}

static const struct driver_option *driver_option(const char *arg) {
  for (size_t i = 0; i < sizeof DRIVER_OPTIONS / sizeof DRIVER_OPTIONS[0];
       i++) {
    const struct driver_option *opt = &DRIVER_OPTIONS[i];
    size_t len = strlen(opt->name);
    if (strncmp(arg, opt->name, len) != 0)
      continue;
    if (!arg[len] || opt->form == ARG || opt->form == JOINED ||
        opt->form == ATTACHED)
      return opt;
  }
  return NULL;
}

/*
 * Native diagnostic-rendering options.  They are handled before the
 * generic -f* fallback so qcc keeps them instead of handing the whole
 * invocation to the host GCC.  Returns 1 when consumed, -1 for an invalid
 * value, and 0 when the argument is not one of ours.
 */
static int apply_diagnostics_option(Config *config, const char *arg) {
  if (!strcmp(arg, "-fdiagnostics-show-caret")) {
    config->diagnostics_show_caret = 1;
    return 1;
  }
  if (!strcmp(arg, "-fno-diagnostics-show-caret")) {
    config->diagnostics_show_caret = 0;
    return 1;
  }
  if (!strcmp(arg, "-fdiagnostics-color") ||
      !strcmp(arg, "-fcolor-diagnostics")) {
    config->diagnostics_color = CONFIG_DIAG_COLOR_ALWAYS;
    return 1;
  }
  if (!strcmp(arg, "-fno-diagnostics-color") ||
      !strcmp(arg, "-fno-color-diagnostics")) {
    config->diagnostics_color = CONFIG_DIAG_COLOR_NEVER;
    return 1;
  }
  if (!strncmp(arg, "-fdiagnostics-color=", 20)) {
    const char *when = arg + 20;
    if (!strcmp(when, "always"))
      config->diagnostics_color = CONFIG_DIAG_COLOR_ALWAYS;
    else if (!strcmp(when, "never"))
      config->diagnostics_color = CONFIG_DIAG_COLOR_NEVER;
    else if (!strcmp(when, "auto"))
      config->diagnostics_color = CONFIG_DIAG_COLOR_AUTO;
    else
      return -1;
    return 1;
  }
  return 0;
}

static int valid_help(const char *value) {
  static const char *classes[] = {"common",   "optimizers",  "params",
                                  "target",   "warnings",    "joined",
                                  "separate", "undocumented"};
  for (;;) {
    if (*value == '^')
      value++;
    size_t len = strcspn(value, ",");
    size_t i = 0;
    while (i < sizeof classes / sizeof classes[0] &&
           (strlen(classes[i]) != len || strncmp(value, classes[i], len)))
      i++;
    if (i == sizeof classes / sizeof classes[0])
      return 0;
    if (!value[len])
      return 1;
    value += len + 1;
  }
}

Config *config_parse(int argc, char **argv) {
  Config *config;
  size_t input_capacity = 0;
  size_t include_capacity = 0;
  size_t quote_capacity = 0, isystem_capacity = 0, idirafter_capacity = 0;
  size_t pp_capacity = 0, forced_capacity = 0;
  int no_more_options = 0, force_c = 0;
  int i;

  config = (Config *)calloc(1, sizeof *config);
  if (!config)
    return NULL;
  config->mode = CONFIG_MODE_LINK;
  config->jobs = 1;
  config->stack_protector = CONFIG_SSP_STRONG;
  config->diagnostics_show_caret = 1;
  config->diagnostics_color = CONFIG_DIAG_COLOR_AUTO;
  config->as_args = calloc(argc + 1, sizeof(char *));
  config->ld_args = calloc(argc + 1, sizeof *config->ld_args);
  config->force_c = calloc(argc + 1, sizeof(int));
  if (!config->as_args || !config->ld_args || !config->force_c) {
    config_release(config);
    return NULL;
  }

  for (i = 1; i < argc; i++) {
    const char *arg = argv[i];
    const struct opt *option;
    const char *optarg = NULL;

    if (strcmp(arg, "-") == 0) {
      if (!no_more_options && (force_c || config->host)) {
        config->host = 1;
        if (push_input(config, &input_capacity, arg) != 0) {
          config_release(config);
          return NULL;
        }
        continue;
      }
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (no_more_options || arg[0] != '-') {
      config->force_c[config->input_count] = force_c;
      const char *ext = strrchr(arg, '.');
      if (!force_c && ext &&
          (!strcmp(ext, ".s") || !strcmp(ext, ".S") || !strcmp(ext, ".cpp") ||
           !strcmp(ext, ".cc") || !strcmp(ext, ".cxx")))
        config->host = 1;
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

    {
      int diagnostics = apply_diagnostics_option(config, arg);
      if (diagnostics < 0)
        goto usage;
      if (diagnostics > 0)
        continue;
    }

    const struct driver_option *driver = driver_option(arg);
    if (driver) {
      const char *value = arg + strlen(driver->name);
      int first = i;
      if (driver->form != FLAG && !*value) {
        if (driver->form == JOINED || i + 1 >= argc)
          goto usage;
        value = argv[++i];
      }
      switch (driver->route) {
      case QUERY:
        if (!strcmp(driver->name, "--help=") && !valid_help(value))
          goto usage;
        if (!strcmp(driver->name, "-print-prog-name="))
          config->program_query = value;
        config->host_query = 1;
        break;
      case LANGUAGE:
        if (!strcmp(value, "c"))
          force_c = 1;
        else if (!strcmp(value, "none"))
          force_c = 0;
        else if (!strcmp(value, "c++") || !strcmp(value, "assembler") ||
                 !strcmp(value, "assembler-with-cpp"))
          config->host = 1;
        else
          goto usage;
        break;
      case STANDARD:
        if (strcmp(value, "c99") && strcmp(value, "iso9899:1999"))
          config->host = 1;
        break;
      case HOST:
        config->host = 1;
        break;
      case PREPROCESS:
        if (apply_preprocess_option(
                config, driver->name, value, &pp_capacity, &forced_capacity,
                &isystem_capacity, &quote_capacity, &idirafter_capacity) != 0) {
          if (config->status == CONFIG_OK) {
            config_release(config);
            return NULL;
          }
          return config;
        }
        break;
      case BOTH:
      case ASSEMBLER:
      case LINKER:
        if (!strcmp(driver->name, "-B") && !config->prefix)
          config->prefix = value;
        for (int j = first; j <= i; j++) {
          if (driver->route != LINKER)
            config->as_args[config->as_count++] = argv[j];
          if (driver->route != ASSEMBLER)
            config->ld_args[config->ld_count++] =
                (struct link_arg){argv[j], config->input_count};
        }
      }
      continue;
    }

    if (!strncmp(arg, "--target=", 9)) {
      option = find_option("--target");
      optarg = arg + 9;
    } else if (!strncmp(arg, "--jobs=", 7)) {
      option = find_option("--jobs");
      optarg = arg + 7;
    } else if (arg[0] == '-' && arg[1] == 'j' && arg[2]) {
      option = find_option("-j");
      optarg = arg + 2;
    } else if ((arg[1] == 'I' || arg[1] == 'o') && arg[2]) {
      option = find_option(arg[1] == 'I' ? "-I" : "-o");
      optarg = arg + 2;
    } else {
      option = find_option(arg);
    }
    if (!option && arg[0] == '-' && arg[1] == 'O') {
      const char *level = arg + 2;
      if (!strcmp(level, "") || !strcmp(level, "0") || !strcmp(level, "1") ||
          !strcmp(level, "2") || !strcmp(level, "3") || !strcmp(level, "s") ||
          !strcmp(level, "z") || !strcmp(level, "g") ||
          !strcmp(level, "fast")) {
        /* The native pipeline runs its optimizer unconditionally; accept
         * standard level spellings instead of falling back to host gcc. */
        continue;
      }
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }
    if (!option && strchr("gfmW", arg[1])) {
      config->host = 1;
      continue;
    }
    if (!option) {
      config->status = CONFIG_USAGE_ERROR;
      return config;
    }

    if (option->argument && !optarg) {
      /* the argument is consumed verbatim, never inspected */
      if (i + 1 >= argc) {
        config->status = CONFIG_USAGE_ERROR;
        return config;
      }
      optarg = argv[++i];
    }

    switch (option->id) {
    case OPT_TIME:
      config->timing = 1;
      break;
    case OPT_PASS:
      config->pass_exit_codes = 1;
      config->as_args[config->as_count++] = argv[i];
      config->ld_args[config->ld_count++] =
          (struct link_arg){argv[i], config->input_count};
      break;
    case OPT_DRY:
      config->dry_run = 1;
      break;
    case OPT_DUMP_VERSION:
      config->status = CONFIG_DUMP_VERSION;
      return config;
    case OPT_HELP:
      config->status = CONFIG_HELP;
      return config;
    case OPT_HELP_SHORT:
      config->status = CONFIG_HELP_SHORT;
      return config;
    case OPT_JOBS: {
      char *end = NULL;
      long value;
      if (!optarg || !*optarg)
        goto usage;
      value = strtol(optarg, &end, 10);
      if (!end || *end != '\0' || value < 1 || value > INT_MAX)
        goto usage;
      config->jobs = (int)value;
      break;
    }
    case OPT_SSP:
      config->stack_protector = CONFIG_SSP_BASIC;
      break;
    case OPT_SSP_STRONG:
      config->stack_protector = CONFIG_SSP_STRONG;
      break;
    case OPT_SSP_ALL:
      config->stack_protector = CONFIG_SSP_ALL;
      break;
    case OPT_NO_SSP:
      config->stack_protector = CONFIG_SSP_NONE;
      break;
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
      char *copy = (char *)malloc(strlen(optarg) + 1);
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
      config->status = CONFIG_UNIMPLEMENTED;
      config->error_opt =
          "-S (assembly output is not supported; use -c for an object)";
      return config;
    case OPT_OBJECT:
      if (config->mode != CONFIG_MODE_PREPROCESS &&
          config->mode != CONFIG_MODE_SYNTAX)
        config->mode = CONFIG_MODE_OBJECT;
      break;
    case OPT_PREPROCESS:
      config->mode = CONFIG_MODE_PREPROCESS;
      break;
    case OPT_DUMP_IR:
      config->mode = CONFIG_MODE_DUMP_IR;
      config->dump_ir = 1;
      break;
    case OPT_TRACE_PASSES:
      config->trace_passes = 1;
      break;
    case OPT_CFF:
      config->cff = 1;
      break;
    case OPT_TARGET:
      if (!optarg || (strcmp(optarg, "amd64_sysv") != 0 &&
                      strcmp(optarg, "amd64_win") != 0))
        goto usage;
      config->target_name = optarg;
      break;
    case OPT_AST:
      config->mode = CONFIG_MODE_DUMP_AST;
      break;
    case OPT_SYNTAX:
      if (config->mode != CONFIG_MODE_PREPROCESS)
        config->mode = CONFIG_MODE_SYNTAX;
      break;
    case OPT_VERBOSE:
      config->verbose = 1;
      break;
    case OPT_SAVE_TEMPS:
    case OPT_KEEP_TEMPS:
      config->keep_temps = 1;
      break;
    case OPT_NO_LINEMARKERS:
    case OPT_NO_WARNINGS:
      break;
    }
  }

  if (config->host_query)
    return config;
  if (!config->input_count) {
    if (argc == 1)
      config->status = CONFIG_HELP_SHORT;
    else
      config->status = config->verbose ? CONFIG_VERSION : CONFIG_USAGE_ERROR;
  }
  if (config->output &&
      (config->mode == CONFIG_MODE_DUMP_AST ||
       (config->input_count > 1 && config->mode != CONFIG_MODE_LINK)))
    config->status = CONFIG_USAGE_ERROR;
  if (config->status == CONFIG_OK && seed_system_paths(config) != 0) {
    config_release(config);
    return NULL;
  }
  return config;
usage:
  config->status = CONFIG_USAGE_ERROR;
  return config;
}

void config_release(Config *config) {
  size_t i;

  if (!config)
    return;
  for (i = 0; i < config->input_count; i++)
    free(config->inputs[i]);
  free(config->inputs);
  free(config->as_args);
  free(config->ld_args);
  free(config->force_c);
  for (i = 0; i < config->include_count; i++)
    free(config->include_paths[i]);
  free(config->include_paths);
  for (i = 0; i < config->quote_count; i++)
    free(config->quote_paths[i]);
  free(config->quote_paths);
  for (i = 0; i < config->isystem_count; i++)
    free(config->isystem_paths[i]);
  free(config->isystem_paths);
  for (i = 0; i < config->idirafter_count; i++)
    free(config->idirafter_paths[i]);
  free(config->idirafter_paths);
  for (i = 0; i < config->system_include_count; i++)
    free(config->system_include_paths[i]);
  free(config->system_include_paths);
  for (i = 0; i < config->pp_directive_count; i++)
    free(config->pp_directives[i]);
  free(config->pp_directives);
  for (i = 0; i < config->forced_include_count; i++)
    free(config->forced_includes[i].path);
  free(config->forced_includes);
  free(config->output);
  free(config);
}

int config_windows_target(const Config *config) {
  if (!config)
    return 0;
  if (config->target_name)
    return !strcmp(config->target_name, "amd64_win");
#ifdef _WIN32
  return 1;
#else
  return 0;
#endif
}

void config_usage(FILE *out) {
  fputs("usage: qcc [options] <source-file> ...\n", out);
}

void config_help(FILE *out) {
  config_usage(out);
  fputs("By default, qcc compiles and links inputs into a.out.\n\nOptions:\n",
        out);
  for (size_t i = 0; i < sizeof OPTIONS / sizeof OPTIONS[0]; i++) {
    const struct opt *opt = &OPTIONS[i];
    int width =
        fprintf(out, "  %s%s%s%s%s", opt->alias ? opt->alias : "",
                opt->alias ? ", " : "", opt->name, opt->argument ? " " : "",
                opt->argument ? opt->argument : "");
    fprintf(out, "%*s%s\n", width < 18 ? 18 - width : 1, "", opt->description);
  }
  for (size_t i = 0; i < sizeof DRIVER_OPTIONS / sizeof DRIVER_OPTIONS[0];
       i++) {
    const struct driver_option *opt = &DRIVER_OPTIONS[i];
    const char *arg = opt->form == FLAG     ? ""
                      : opt->form == JOINED ? "VALUE"
                                            : " ARG";
    fprintf(out, "  %s%-*s %s%s\n", opt->name, 32 - (int)strlen(opt->name), arg,
            opt->description, opt->route == HOST ? " (GCC)" : "");
  }
  fputs("  -fdiagnostics-show-caret        Show source line and caret for "
        "errors\n",
        out);
  fputs("  -fno-diagnostics-show-caret     Disable source line and caret "
        "rendering\n",
        out);
  fputs("  -fdiagnostics-color[=WHEN]      Color diagnostics: auto, always, "
        "never\n",
        out);
  fputs("  -fno-diagnostics-color          Never color diagnostics\n", out);
  fputs("  GCC options select GCC for the entire invocation.\n", out);
  fputs("  -g*, -f*, -m*, -W*, --param  Use GCC for host-specific options\n",
        out);
  fputs("  -O0, -O1, -O2, -O3, -Os, -Ofast  Native optimizer levels\n", out);
  fputs("  --              Treat remaining arguments as input files\n", out);
}

void config_help_short(FILE *out) {
  fputs("usage: qcc [options] <source-file> ...\n", out);
  fputs("\nCommon options:\n", out);
  fputs("  -h                         Show this short help and exit\n", out);
  fputs("  --help                     Show all options and exit\n", out);
  fputs("  --version                  Print the compiler version and exit\n",
        out);
  fputs("  -o FILE                    Write output to FILE\n", out);
  fputs("  -c                         Compile and assemble, but do not link\n",
        out);
  fputs("  -S                         Rejected (native backend emits objects)\n",
        out);
  fputs("  -E                         Preprocess only\n", out);
  fputs("  -I DIR                     Add DIR to the include search path\n",
        out);
  fputs("  -D NAME[=VALUE]            Define a preprocessor macro\n", out);
  fputs("  -U NAME                    Undefine a preprocessor macro\n", out);
  fputs("  -j N, --jobs N             Compile up to N inputs in parallel\n",
        out);
  fputs("  -v                         Show commands as they run\n", out);
  fputs("  -fsyntax-only              Check syntax and types without emitting "
        "code\n",
        out);
  fputs("\nRun 'qcc --help' for the complete option list.\n", out);
}
