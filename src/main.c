#ifndef _WIN32
#include <dirent.h>
#endif
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <time.h>

#include "qcc/error.h"
#include "qcc/ir_emit.h"
#include "qcc/path.h"
#include "qcc/qcc.h"
#include "qcc/regalloc.h"
#include "qcc/toolchain.h"
#include "qcc/win_compat.h"

#ifdef _WIN32
#ifndef X_OK
#define X_OK 0
#endif
#define unlink _unlink
#define chmod _chmod
#define access _access
#endif

static char *append_suffix(const char *base, const char *suffix) {
  size_t base_len = strlen(base);
  size_t suffix_len = strlen(suffix);
  char *out;

  if (base_len > (size_t)-1 - suffix_len - 1)
    return NULL;
  out = (char *)malloc(base_len + suffix_len + 1);
  if (!out)
    return NULL;
  memcpy(out, base, base_len);
  memcpy(out + base_len, suffix, suffix_len + 1);
  return out;
}

/* Mode a newly created ordinary file had under fopen("wb"). */
static mode_t output_creation_mode(mode_t base) {
#ifdef _WIN32
  return base;
#else
  mode_t mask = umask(0);
  umask(mask);
  return base & ~mask;
#endif
}

static int create_temp_fd(char *tmpl) {
#ifdef _WIN32
  char *mark = strstr(tmpl, "XXXXXX");
  unsigned long attempt;
  if (!mark) {
    errno = EINVAL;
    return -1;
  }
  for (attempt = 0; attempt < 1024; attempt++) {
    unsigned long value = (unsigned long)GetCurrentProcessId() * 2654435761UL +
                          (unsigned long)GetTickCount() +
                          (unsigned long)_getpid() * 7919UL + attempt;
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    int fd;
    int i;
    for (i = 0; i < 6; i++) {
      mark[i] = digits[value % 36];
      value /= 36;
    }
    fd = _open(tmpl, _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY,
               _S_IREAD | _S_IWRITE);
    if (fd >= 0)
      return fd;
    if (errno != EEXIST)
      return -1;
  }
  errno = EEXIST;
  return -1;
#else
  return mkstemp(tmpl);
#endif
}

static int replace_file(const char *src, const char *dst) {
#ifdef _WIN32
  if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING))
    return 0;
  errno = EIO;
  return -1;
#else
  return rename(src, dst);
#endif
}

static const char *last_dir_sep(const char *path) {
  const char *slash = strrchr(path, '/');
#ifdef _WIN32
  const char *back = strrchr(path, '\\');
  if (back && (!slash || back > slash))
    slash = back;
#endif
  return slash;
}

static double monotonic_seconds(void) {
#ifdef _WIN32
  LARGE_INTEGER freq, now;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  return (double)now.QuadPart / (double)freq.QuadPart;
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

static char *resolve_input_path(const char *path) {
#ifdef _WIN32
  return _fullpath(NULL, path, 0);
#else
  return realpath(path, NULL);
#endif
}

static int make_adjacent_template(const char *dst, char **path_out) {
  static const char suffix[] = ".qcc.XXXXXX";
  size_t len = strlen(dst);
  char *path;

  if (len > (size_t)-1 - sizeof suffix) {
    fprintf(stderr, "qcc: error: output path is too long\n");
    return -1;
  }
  path = (char *)malloc(len + sizeof suffix);
  if (!path) {
    fprintf(stderr, "qcc: error: out of memory\n");
    return -1;
  }
  memcpy(path, dst, len);
  memcpy(path + len, suffix, sizeof suffix);
  *path_out = path;
  return 0;
}

/* Create the output temp with mkstemp and an fopen-compatible mode. */
static int open_output_temp(const char *dst, char **tmp_out, FILE **out_out) {
  char *tmp = NULL;
  int fd;
  FILE *out;

  if (make_adjacent_template(dst, &tmp) != 0)
    return -1;
  fd = create_temp_fd(tmp);
  if (fd < 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    free(tmp);
    return -1;
  }
#ifndef _WIN32
  if (fchmod(fd, output_creation_mode(0666)) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    close(fd);
    unlink(tmp);
    free(tmp);
    return -1;
  }
#endif
  out = fdopen(fd, "wb");
  if (!out) {
    int saved = errno;
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(saved));
    close(fd);
    unlink(tmp);
    free(tmp);
    return -1;
  }
  *tmp_out = tmp;
  *out_out = out;
  return 0;
}

/* Reserve a unique adjacent path for a tool that will write the output. */
static int create_tool_temp(const char *dst, char **tmp_out) {
  char *tmp = NULL;
  int fd;
  int saved = 0;

  if (make_adjacent_template(dst, &tmp) != 0)
    return -1;
  fd = create_temp_fd(tmp);
  if (fd < 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    free(tmp);
    return -1;
  }
#ifndef _WIN32
  if (fchmod(fd, output_creation_mode(0666)) != 0)
    saved = errno;
#endif
  if (close(fd) != 0 && saved == 0)
    saved = errno;
  if (saved != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(saved));
    unlink(tmp);
    free(tmp);
    return -1;
  }
  *tmp_out = tmp;
  return 0;
}

static int commit_tool_temp(const char *tmp, const char *dst, mode_t base) {
#ifndef _WIN32
  if (chmod(tmp, output_creation_mode(base)) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    unlink(tmp);
    return -1;
  }
#else
  (void)base;
#endif
  if (replace_file(tmp, dst) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    unlink(tmp);
    return -1;
  }
  return 0;
}

static int copy_file(const char *src, const char *dst) {
  FILE *in = NULL, *out = NULL;
  char buf[8192];
  size_t n;
  char *tmp = NULL;
  int status = 1;

  if (open_output_temp(dst, &tmp, &out) != 0)
    return 1;
  in = fopen(src, "rb");
  if (!in) {
    fprintf(stderr, "qcc: error: cannot open '%s': %s\n", src, strerror(errno));
    goto done;
  }
  while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
              strerror(errno));
      goto done;
    }
  }
  if (ferror(in)) {
    fprintf(stderr, "qcc: error: cannot read '%s': %s\n", src, strerror(errno));
    goto done;
  }
  if (fclose(out) != 0) {
    out = NULL;
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    goto done;
  }
  out = NULL;
  if (replace_file(tmp, dst) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
            strerror(errno));
    goto done;
  }
  status = 0;
done:
  if (in)
    fclose(in);
  if (out)
    fclose(out);
  if (status != 0)
    unlink(tmp);
  free(tmp);
  return status;
}

static void remove_dir_contents(const char *dir) {
#ifdef _WIN32
  char *pattern = path_join(dir, "*");
  WIN32_FIND_DATAA data;
  HANDLE handle;

  if (!pattern)
    return;
  handle = FindFirstFileA(pattern, &data);
  free(pattern);
  if (handle != INVALID_HANDLE_VALUE) {
    do {
      char *path;
      if (!strcmp(data.cFileName, ".") || !strcmp(data.cFileName, ".."))
        continue;
      path = path_join(dir, data.cFileName);
      if (!path)
        continue;
      if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        DeleteFileA(path);
      free(path);
    } while (FindNextFileA(handle, &data));
    FindClose(handle);
  }
  RemoveDirectoryA(dir);
#else
  DIR *d = opendir(dir);
  struct dirent *ent;

  if (!d)
    return;
  while ((ent = readdir(d)) != NULL) {
    char *path;
    if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
      continue;
    path = path_join(dir, ent->d_name);
    if (!path)
      continue;
    unlink(path);
    free(path);
  }
  closedir(d);
  rmdir(dir);
#endif
}

static char *output_path_for(const Config *config, const char *input,
                             const char *suffix) {
  const char *base = last_dir_sep(input);
  const char *dot;
  size_t stem_len;
  char *out;

  if (config->output)
    return strdup(config->output);
  base = base ? base + 1 : input;
  dot = strrchr(base, '.');
  stem_len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
  out = (char *)malloc(stem_len + strlen(suffix) + 1);
  if (!out)
    return NULL;
  memcpy(out, base, stem_len);
  strcpy(out + stem_len, suffix);
  return out;
}

static char *stem_name(const char *input) {
  const char *base = last_dir_sep(input);
  const char *dot;
  size_t len;
  char *out;

  base = base ? base + 1 : input;
  dot = strrchr(base, '.');
  len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
  out = (char *)malloc(len + 1);
  if (!out)
    return NULL;
  memcpy(out, base, len);
  out[len] = '\0';
  return out;
}

static char *make_temp_dir(void) {
  const char *tmp = getenv("TMPDIR");
  static const char suffix[] = "qcc-XXXXXX";
  size_t len, need;
  char *dir;
  int sep;
#ifdef _WIN32
  char base[MAX_PATH];
  unsigned long attempt;
  int i;

  if (!tmp || !*tmp)
    tmp = getenv("TEMP");
  if (!tmp || !*tmp)
    tmp = getenv("TMP");
  if (!tmp || !*tmp) {
    if (GetTempPathA(sizeof base, base) == 0)
      tmp = ".";
    else
      tmp = base;
  }
#else
  (void)sep;
  if (!tmp || !*tmp)
    tmp = "/tmp";
#endif
  len = strlen(tmp);
  sep = (tmp[len - 1] == '/' || tmp[len - 1] == '\\') ? 0 : 1;
  need = len + sep + sizeof suffix;
  dir = (char *)malloc(need);
  if (!dir) {
    fprintf(stderr, "qcc: error: out of memory\n");
    return NULL;
  }
  snprintf(dir, need, "%s%sqcc-XXXXXX", tmp, sep ? "/" : "");
#ifdef _WIN32
  {
    char *mark = strstr(dir, "XXXXXX");
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    for (attempt = 0; attempt < 1024; attempt++) {
      unsigned long value = (unsigned long)GetCurrentProcessId() * 2654435761UL +
                            (unsigned long)GetTickCount() +
                            (unsigned long)_getpid() * 7919UL + attempt;
      for (i = 0; i < 6; i++) {
        mark[i] = digits[value % 36];
        value /= 36;
      }
      if (CreateDirectoryA(dir, NULL))
        return dir;
      if (GetLastError() != ERROR_ALREADY_EXISTS)
        break;
    }
    errno = EIO;
    fprintf(stderr, "qcc: error: cannot create temporary directory: %s\n",
            strerror(errno));
    free(dir);
    return NULL;
  }
#else
  if (!mkdtemp(dir)) {
    fprintf(stderr, "qcc: error: cannot create temporary directory: %s\n",
            strerror(errno));
    free(dir);
    return NULL;
  }
  return dir;
#endif
}

static int preprocess_file(const Config *config, const char *file);
static int compile_file(const Config *config, const char *file);

static int compile_to_ir(Unit *unit) {
  int status;

  status = unit_compile(unit);
  if (status != 0)
    return status > 0 ? status : 1;
  status = unit_lower(unit);
  if (status != 0)
    return status > 0 ? status : 1;
  return 0;
}

static int dump_ir(const Config *config, Unit *unit, const char *file) {
  char *outpath = NULL;
  char *tmp = NULL;
  FILE *out = stdout;
  int status = 1;

  (void)file;
  if (config->output) {
    outpath = strdup(config->output);
    if (!outpath) {
      fprintf(stderr, "qcc: error: out of memory\n");
      return 1;
    }
    if (open_output_temp(outpath, &tmp, &out) != 0)
      goto done;
  }
  if (ir_dump(unit->ir, out) != 0) {
    fprintf(stderr, "qcc: error: cannot emit IR\n");
    goto done;
  }
  if (out != stdout) {
    if (fclose(out) != 0) {
      out = NULL;
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
              strerror(errno));
      goto done;
    }
    out = NULL;
    if (replace_file(tmp, outpath) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
              strerror(errno));
      goto done;
    }
  }
  status = 0;
done:
  if (out && out != stdout)
    fclose(out);
  if (status != 0 && tmp)
    unlink(tmp);
  free(tmp);
  free(outpath);
  return status;
}

static void print_command(char **args, int quote) {
  for (size_t i = 0; args[i]; i++) {
    if (i)
      fputc(' ', stderr);
    if (quote)
      fputc('"', stderr);
    for (const char *p = args[i]; *p; p++) {
      if (quote && (*p == '"' || *p == '\\'))
        fputc('\\', stderr);
      fputc(*p, stderr);
    }
    if (quote)
      fputc('"', stderr);
  }
  fputc('\n', stderr);
}

static int run_tool(const Config *config, char **args) {
  double start = 0;
  if (config->verbose || config->dry_run)
    print_command(args, config->dry_run);
  if (config->dry_run)
    return 0;
  if (config->timing)
    start = monotonic_seconds();
  int code = tool_run(args);
  if (config->timing) {
    double end = monotonic_seconds();
    fprintf(stderr, "# %s %.6fs\n", args[0], end - start);
  }
  return config->pass_exit_codes ? code : code != 0;
}

/* QBE is a QCC component, so GCC cannot locate it for us. */
static char *find_program(const char *name, const char *paths) {
  if (!paths || strchr(name, '/')
#ifdef _WIN32
      || strchr(name, '\\')
#endif
  )
    return NULL;
  const char *dir = paths;
  for (;;) {
#ifdef _WIN32
    const char *seps = ";";
#else
    const char *seps = ":";
#endif
    size_t len = strcspn(dir, seps);
    size_t need = len + strlen(name) + 3;
    char *path = malloc(need);
    if (!path)
      return NULL;
    snprintf(path, need, "%.*s/%s", len ? (int)len : 1, len ? dir : ".", name);
    if (!access(path, X_OK))
      return path;
#ifdef _WIN32
    {
      char *exe = malloc(need + 4);
      if (exe) {
        snprintf(exe, need + 4, "%s", path);
        strcat(exe, ".exe");
        if (!access(exe, X_OK)) {
          free(path);
          return exe;
        }
        free(exe);
      }
    }
#endif
    free(path);
    if (!dir[len])
      return NULL;
    dir += len + 1;
  }
}

/* Keep -B overrides first. A private backend moves with the driver, including
 * when a staged installation is relocated from DESTDIR. */
static char *qbe_program(const Config *config) {
  char *path = find_program("qbe", config->prefix);
  if (path)
    return path;
  /* Prefer a private backend beside the driver, even when no compile-time
   * bundled-backend flag was requested; the lookup is harmless if absent. */
#ifdef _WIN32
  {
    char exe[4096];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
    if (n > 0 && (size_t)n < sizeof exe) {
      char *base = (char *)last_dir_sep(exe);
      if (base && sizeof exe - (size_t)(base - exe) >= sizeof "/qcc-qbe") {
        strcpy(base, "/qcc-qbe");
        if (access(exe, X_OK) == 0)
          return strdup(exe);
        strcpy(base, "/qcc-qbe.exe");
        if (access(exe, X_OK) == 0)
          return strdup(exe);
      }
    }
  }
#else
  char exe[4096];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe);
  if (n > 0 && (size_t)n < sizeof exe) {
    exe[n] = '\0';
    char *base = strrchr(exe, '/');
    if (base && sizeof exe - (size_t)(base - exe) >= sizeof "/qcc-qbe") {
      strcpy(base, "/qcc-qbe");
      if (access(exe, X_OK) == 0)
        return strdup(exe);
    }
  }
#endif
  return strdup("qbe");
}

/* Native assembler/linker driver for the selected backend target. Windows
 * assembly is COFF and must go through the mingw driver; SysV uses cc. */
static const char *host_cc(const Config *config) {
  return config_windows_target(config) ? "x86_64-w64-mingw32-gcc" : "cc";
}

/* GCC owns its own option ordering, phase selection, dry run and timing. */
static int host_driver(const Config *config, char **argv) {
  if (config->mode == CONFIG_MODE_DUMP_AST ||
      config->mode == CONFIG_MODE_DUMP_IR) {
    fputs("qcc: error: QCC dumps require the native C99 frontend\n", stderr);
    return 2;
  }
  if (config->qbe_target) {
    fputs("qcc: error: --target requires the native C99 frontend\n", stderr);
    return 2;
  }
  if (config->program_query && !strcmp(config->program_query, "qbe")) {
    char *path = qbe_program(config);
    if (path && !strcmp(path, "qbe")) {
      free(path);
      path = find_program("qbe", getenv("PATH"));
    }
    puts(path ? path : "qbe");
    free(path);
    return 0;
  }
  argv[0] = "gcc";
  if (config->verbose)
    print_command(argv, 1);
#ifdef _WIN32
  {
    intptr_t rc = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);
    if (rc < 0) {
      fprintf(stderr, "qcc: error: cannot run gcc: %s\n", strerror(errno));
      return 1;
    }
    return (int)rc;
  }
#else
  execvp(argv[0], argv);
  fprintf(stderr, "qcc: error: cannot run gcc: %s\n", strerror(errno));
  return 1;
#endif
}

static int append_stack_chk_helper(const char *asmpath,
                                   const Config *config) {
  static const char intrinsics[] =
      "\n\t.text\n"
      "\t.local __qcc_mm_lfence\n"
      "\t.type __qcc_mm_lfence, @function\n"
      "__qcc_mm_lfence:\n"
      "\tlfence\n"
      "\tret\n"
      "\t.local __qcc_mm_mfence\n"
      "\t.type __qcc_mm_mfence, @function\n"
      "__qcc_mm_mfence:\n"
      "\tmfence\n"
      "\tret\n"
      "\t.local __qcc_mm_sfence\n"
      "\t.type __qcc_mm_sfence, @function\n"
      "__qcc_mm_sfence:\n"
      "\tsfence\n"
      "\tret\n"
      "\t.local __qcc_mm_pause\n"
      "\t.type __qcc_mm_pause, @function\n"
      "__qcc_mm_pause:\n"
      "\tpause\n"
      "\tret\n"
      "\t.local __qcc_rdtsc\n"
      "\t.type __qcc_rdtsc, @function\n"
      "__qcc_rdtsc:\n"
      "\trdtsc\n"
      "\tshlq $32, %rdx\n"
      "\torq %rdx, %rax\n"
      "\tret\n"
      "\t.local __qcc_rdtscp\n"
      "\t.type __qcc_rdtscp, @function\n"
      "__qcc_rdtscp:\n"
      "\trdtscp\n"
      "\tshlq $32, %rdx\n"
      "\torq %rdx, %rax\n"
      "\tmovl %ecx, (%rdi)\n"
      "\tret\n";
  static const char guard_helper[] =
      "\t.local __qcc_stack_chk_guard\n"
      "\t.type __qcc_stack_chk_guard, @function\n"
      "__qcc_stack_chk_guard:\n"
      "\tmovq %fs:0x28, %rax\n"
      "\tret\n"
      "\t.local __qcc_stack_chk_guard_init\n"
      "\t.type __qcc_stack_chk_guard_init, @function\n"
      "__qcc_stack_chk_guard_init:\n"
      "\tmovq %fs:0x28, %rax\n"
      "\tmovq %rax, (%rdi)\n"
      "\tret\n";
  static const char intrinsics_win[] =
      "\n\t.text\n"
      "__qcc_mm_lfence:\n"
      "\tlfence\n"
      "\tret\n"
      "__qcc_mm_mfence:\n"
      "\tmfence\n"
      "\tret\n"
      "__qcc_mm_sfence:\n"
      "\tsfence\n"
      "\tret\n"
      "__qcc_mm_pause:\n"
      "\tpause\n"
      "\tret\n"
      "__qcc_rdtsc:\n"
      "\trdtsc\n"
      "\tshlq $32, %rdx\n"
      "\torq %rdx, %rax\n"
      "\tret\n"
      "__qcc_rdtscp:\n"
      "\trdtscp\n"
      "\tshlq $32, %rdx\n"
      "\torq %rdx, %rax\n"
      "\tmovl %ecx, (%rcx)\n"
      "\tret\n";
  static const char guard_helper_win[] =
      "__qcc_stack_chk_guard:\n"
      "\tmovq __security_cookie(%rip), %rax\n"
      "\tret\n"
      "__qcc_stack_chk_guard_init:\n"
      "\tmovq __security_cookie(%rip), %rax\n"
      "\tmovq %rax, (%rcx)\n"
      "\tret\n";
  const char *intr = intrinsics;
  const char *guard = guard_helper;
  FILE *f;
  if (config_windows_target(config)) {
    intr = intrinsics_win;
    guard = guard_helper_win;
  }
  f = fopen(asmpath, "a");
  if (!f) {
    fprintf(stderr, "qcc: error: cannot append runtime helpers: %s\n",
            strerror(errno));
    return -1;
  }
  if (fputs(intr, f) == EOF) {
    fclose(f);
    fprintf(stderr, "qcc: error: cannot append runtime helpers: %s\n",
            strerror(errno));
    return -1;
  }
  if (config && config->stack_protector != CONFIG_SSP_NONE &&
      fputs(guard, f) == EOF) {
    fclose(f);
    fprintf(stderr, "qcc: error: cannot append runtime helpers: %s\n",
            strerror(errno));
    return -1;
  }
  if (fclose(f) != 0) {
    fprintf(stderr, "qcc: error: cannot append runtime helpers: %s\n",
            strerror(errno));
    return -1;
  }
  return 0;
}

static int append_module_asm_helpers(const IrModule *module,
                                     const char *asmpath) {
  FILE *f;
  if (!module || !module->asm_first)
    return 0;
  f = fopen(asmpath, "a");
  if (!f) {
    fprintf(stderr, "qcc: error: cannot append inline asm helpers: %s\n",
            strerror(errno));
    return -1;
  }
  for (const IrAsmHelper *h = module->asm_first; h; h = h->next) {
    if (fputc('\n', f) == EOF || fputs(h->body, f) == EOF) {
      fclose(f);
      fprintf(stderr, "qcc: error: cannot append inline asm helpers: %s\n",
              strerror(errno));
      return -1;
    }
  }
  if (fclose(f) != 0) {
    fprintf(stderr, "qcc: error: cannot append inline asm helpers: %s\n",
            strerror(errno));
    return -1;
  }
  return 0;
}

static int emit_and_toolchain(const Config *config, Unit *unit,
                              const char *file) {
  char *tmpdir = NULL;
  char *base = NULL, *ilpath = NULL, *asmpath = NULL, *target_tmp = NULL;
  char *stem = NULL, *target = NULL;
  FILE *il = NULL;
  const char *suffix = NULL;
  RegAllocPlacement *placement = NULL;
  char *qbe_argv[8];
  char **cc_argv = NULL;
  int status = 1;
  int keep = config->keep_temps;

  stem = stem_name(file);
  suffix = config->mode == CONFIG_MODE_ASSEMBLY ? ".s" : ".o";
  target = output_path_for(config, file, suffix);
  if (!stem || !target) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }
  if (config->dry_run) {
    tmpdir = strdup("<tmp>");
    if (!tmpdir) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto done;
    }
  } else {
    tmpdir = make_temp_dir();
    if (!tmpdir)
      goto done;
  }
  base = path_join(tmpdir, stem);
  if (base) {
    ilpath = append_suffix(base, ".ssa");
    asmpath = append_suffix(base, ".s");
  }
  if (!base || !ilpath || !asmpath) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }

  if (config->dry_run)
    goto commands;
  il = fopen(ilpath, "wb");
  if (!il) {
    fprintf(stderr, "qcc: error: cannot write temporary file: %s\n",
            strerror(errno));
    goto done;
  }
  if (regalloc_finalize(unit->ir, &placement) != 0) {
    fprintf(stderr, "qcc: error: cannot place registers\n");
    goto done;
  }
  if (ir_emit_qbe(unit->ir, placement, il) != 0) {
    fprintf(stderr, "qcc: error: cannot emit QBE IL\n");
    goto done;
  }
  if (fclose(il) != 0) {
    il = NULL;
    fprintf(stderr, "qcc: error: cannot write temporary file: %s\n",
            strerror(errno));
    goto done;
  }
  il = NULL;

commands:
  qbe_argv[0] = qbe_program(config);
  if (!qbe_argv[0])
    goto done;
  qbe_argv[1] = (char *)"-t";
  qbe_argv[2] =
      (char *)(config->qbe_target ? config->qbe_target : "amd64_sysv");
  qbe_argv[3] = (char *)"-o";
  qbe_argv[4] = asmpath;
  qbe_argv[5] = ilpath;
  qbe_argv[6] = NULL;
  status = run_tool(config, qbe_argv);
  free(qbe_argv[0]);
  if (status != 0 || (config->dry_run && config->mode == CONFIG_MODE_ASSEMBLY))
    goto done;

  if (!config->dry_run && append_stack_chk_helper(asmpath, config) != 0) {
    status = 1;
    goto done;
  }
  if (!config->dry_run && unit && append_module_asm_helpers(unit->ir, asmpath) != 0) {
    status = 1;
    goto done;
  }

  if (config->mode == CONFIG_MODE_ASSEMBLY) {
    status = copy_file(asmpath, target);
    goto done;
  }

  if (!config->dry_run && create_tool_temp(target, &target_tmp) != 0) {
    status = 1;
    goto done;
  }
  cc_argv = calloc(config->as_count + 6, sizeof *cc_argv);
  if (!cc_argv) {
    status = 1;
    goto done;
  }
  size_t n = 0;
  cc_argv[n++] = (char *)host_cc(config);
  cc_argv[n++] = "-c";
  for (size_t i = 0; i < config->as_count; i++)
    cc_argv[n++] = config->as_args[i];
  cc_argv[n++] = asmpath;
  cc_argv[n++] = "-o";
  cc_argv[n++] = config->dry_run ? target : target_tmp;
  status = run_tool(config, cc_argv);
  if (config->dry_run)
    goto done;
  if (status != 0) {
    unlink(target_tmp);
    goto done;
  }
  status = commit_tool_temp(target_tmp, target, 0666) != 0 ? 1 : 0;
done:
  regalloc_placement_free(placement);
  if (il)
    fclose(il);
  if (target_tmp && status != 0)
    unlink(target_tmp);
  free(cc_argv);
  if (tmpdir && !config->dry_run && keep)
    fprintf(stderr, "qcc: temporary files in %s\n", tmpdir);
  if (tmpdir && !config->dry_run && !keep)
    remove_dir_contents(tmpdir);
  free(base);
  free(ilpath);
  free(asmpath);
  free(target_tmp);
  free(tmpdir);
  free(stem);
  free(target);
  return status;
}

static int preprocess_file(const Config *config, const char *file) {
  /* -E: scan and preprocess without classifying or parsing. */
  Unit *unit;
  int status = 1;
  FILE *out = stdout;
  char *outpath = NULL, *tmp = NULL;

  unit = unit_create();
  if (unit)
    unit_set_config(unit, config);
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }
  if (unit_preprocess(unit) != 0) {
    unit_destroy(unit);
    return 1;
  }
  if (config->output) {
    outpath = strdup(config->output);
    if (!outpath) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto done;
    }
    if (open_output_temp(outpath, &tmp, &out) != 0)
      goto done;
  }
  if (unit_dump_pp(unit, out) != 0) {
    fprintf(stderr, "qcc: error: cannot emit preprocessed stream\n");
    goto done;
  }
  if (out != stdout) {
    if (fclose(out) != 0) {
      out = NULL;
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
              strerror(errno));
      goto done;
    }
    out = NULL;
    if (replace_file(tmp, outpath) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
              strerror(errno));
      goto done;
    }
  }
  status = 0;
done:
  if (out && out != stdout)
    fclose(out);
  if (status != 0 && tmp)
    unlink(tmp);
  free(tmp);
  free(outpath);
  unit_destroy(unit);
  return status;
}

static int compile_file(const Config *config, const char *file) {
  Unit *unit;
  int status;

  if (config->dry_run) {
    const char *mode = "--dump-ir";
    switch (config->mode) {
    case CONFIG_MODE_DUMP_AST:
      mode = "--dump-ast";
      break;
    case CONFIG_MODE_PREPROCESS:
      mode = "-E";
      break;
    case CONFIG_MODE_SYNTAX:
      mode = "-fsyntax-only";
      break;
    default:
      break;
    }
    char *frontend[] = {"qcc", (char *)mode, (char *)file, NULL};
    print_command(frontend, 1);
    if (config->mode == CONFIG_MODE_OBJECT ||
        config->mode == CONFIG_MODE_ASSEMBLY)
      return emit_and_toolchain(config, NULL, file);
    return 0;
  }

  unit = unit_create();
  if (unit)
    unit_set_config(unit, config);
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }

  if (config->mode == CONFIG_MODE_DUMP_AST ||
      config->mode == CONFIG_MODE_SYNTAX) {
    status = unit_compile(unit);
    if (status == 0 && config->mode == CONFIG_MODE_DUMP_AST)
      ast_dump(unit->tree, 0);
    else if (status < 0)
      status = 1;
    unit_destroy(unit);
    return status;
  }

  if (config->mode == CONFIG_MODE_PREPROCESS) {
    unit_destroy(unit);
    return preprocess_file(config, file);
  }

  status = compile_to_ir(unit);
  if (status != 0) {
    unit_destroy(unit);
    return status;
  }

  if (config->mode == CONFIG_MODE_DUMP_IR) {
    status = dump_ir(config, unit, file);
  } else {
    status = emit_and_toolchain(config, unit, file);
  }
  unit_destroy(unit);
  return status;
}

/* Compile each translation unit independently, then link once in input order.
 */
static char *indexed_object_path(const char *dir, size_t index) {
  size_t len = strlen(dir) + 32;
  char *path = (char *)malloc(len);
  int written;

  if (!path)
    return NULL;
  written = snprintf(path, len, "%s/%zu.o", dir, index);
  if (written < 0 || (size_t)written >= len) {
    free(path);
    return NULL;
  }
  return path;
}

typedef int (*InputTask)(const Config *config, size_t index, void *ctx);

static int wait_status_code(int status) {
#ifndef _WIN32
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  if (WIFSIGNALED(status))
    return 128 + WTERMSIG(status);
#else
  (void)status;
#endif
  return 1;
}

/* Fork up to jobs workers, each compiling one selected input.  Children exit
 * with the compilation status; the parent waits for all and records codes in
 * input order so diagnostics and final status are deterministic. */
static int run_tasks_parallel(const Config *config, size_t n,
                              const unsigned char *selected, InputTask task,
                              void *ctx, int *codes) {
#ifdef _WIN32
  size_t i;
  (void)codes;
  for (i = 0; i < n; i++)
    if (selected[i])
      codes[i] = task(config, i, ctx);
  return 0;
#else
  size_t jobs = config->jobs > 0 ? (size_t)config->jobs : 1;
  size_t next = 0, active = 0;
  pid_t *pids;
  size_t *idxs;
  int failed = 0;

  if (jobs > n)
    jobs = n;
  if (jobs < 1)
    jobs = 1;
  pids = calloc(jobs, sizeof *pids);
  idxs = calloc(jobs, sizeof *idxs);
  if (!pids || !idxs) {
    fprintf(stderr, "qcc: error: out of memory\n");
    free(pids);
    free(idxs);
    return -1;
  }
  while (next < n || active > 0) {
    while (!failed && active < jobs) {
      pid_t pid;
      while (next < n && !selected[next])
        next++;
      if (next >= n)
        break;
      fflush(NULL);
      pid = fork();
      if (pid < 0) {
        fprintf(stderr, "qcc: error: cannot create compiler process: %s\n",
                strerror(errno));
        failed = 1;
        break;
      }
      if (pid == 0) {
        int code = task(config, next, ctx);
        fflush(NULL);
        _exit(code == 0 ? 0 : (code & 0xff ? code & 0xff : 1));
      }
      pids[active] = pid;
      idxs[active] = next;
      active++;
      next++;
    }
    if (active > 0) {
      int status = 0;
      pid_t done;
      size_t slot = active;
      do {
        done = waitpid(-1, &status, 0);
      } while (done < 0 && errno == EINTR);
      if (done < 0) {
        fprintf(stderr, "qcc: error: cannot wait for compiler process: %s\n",
                strerror(errno));
        failed = 1;
        break;
      }
      for (size_t k = 0; k < active; k++)
        if (pids[k] == done) {
          slot = k;
          break;
        }
      if (slot < active) {
        codes[idxs[slot]] = wait_status_code(status);
        active--;
        pids[slot] = pids[active];
        idxs[slot] = idxs[active];
      }
    } else if (failed) {
      break;
    }
  }
  free(pids);
  free(idxs);
  return failed ? -1 : 0;
#endif
}

typedef struct {
  const Config *object;
  char **objects;
} LinkCompileCtx;

static int link_compile_task(const Config *config, size_t index, void *ctx) {
  LinkCompileCtx *link = (LinkCompileCtx *)ctx;
  Config object = *link->object;
  object.output = link->objects[index];
  return compile_file(&object, config->inputs[index]);
}

static int compile_input_task(const Config *config, size_t index, void *ctx) {
  (void)ctx;
  return compile_file(config, config->inputs[index]);
}

static int link_inputs(const Config *config) {
  Config object = *config;
  const char *target = config->output ? config->output : "a.out";
  size_t n = config->input_count;
  char *dir = NULL;
  char **objects = calloc(n, sizeof *objects);
  char **args = calloc(n + config->ld_count + 6, sizeof *args);
  unsigned char *needs = calloc(n, sizeof *needs);
  int *codes = calloc(n, sizeof *codes);
  char *tmp = NULL;
  int status = 1, highest = 0;

  if (!objects || !args || !needs || !codes) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }
  if (config->dry_run) {
    dir = strdup("<tmp>");
    if (!dir) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto done;
    }
  } else {
    dir = make_temp_dir();
    if (!dir)
      goto done;
  }

  object.mode = CONFIG_MODE_OBJECT;
  args[0] = (char *)host_cc(config);
  for (size_t i = 0; i < n; i++) {
    const char *input = config->inputs[i];
    const char *ext = strrchr(input, '.');
    char *path;
    if (!config->force_c[i] && ext &&
        (!strcmp(ext, ".o") || !strcmp(ext, ".a"))) {
      objects[i] = config->dry_run ? strdup(input) : resolve_input_path(input);
      if (!objects[i]) {
        fprintf(stderr, "qcc: error: %s: %s\n", input, strerror(errno));
        goto cleanup;
      }
      continue;
    }
    /* Index names keep equal basenames from different directories distinct. */
    path = indexed_object_path(dir, i);
    if (!path) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto cleanup;
    }
    objects[i] = path;
    needs[i] = 1;
  }
  if (config->dry_run || config->jobs <= 1) {
    for (size_t i = 0; i < n; i++) {
      int code;
      if (!needs[i])
        continue;
      object.output = objects[i];
      code = compile_file(&object, config->inputs[i]);
      if (code != 0) {
        if (!config->pass_exit_codes) {
          status = code;
          goto cleanup;
        }
        if (code > highest)
          highest = code;
      }
    }
  } else {
    LinkCompileCtx ctx = {&object, objects};
    if (run_tasks_parallel(config, n, needs, link_compile_task, &ctx, codes) !=
        0) {
      status = 1;
      goto cleanup;
    }
    for (size_t i = 0; i < n; i++) {
      if (!needs[i] || codes[i] == 0)
        continue;
      if (!config->pass_exit_codes) {
        status = codes[i];
        goto cleanup;
      }
      if (codes[i] > highest)
        highest = codes[i];
    }
  }
  if (highest) {
    status = highest;
    goto cleanup;
  }
  if (!config->dry_run && create_tool_temp(target, &tmp) != 0) {
    status = 1;
    goto cleanup;
  }
  /* Preserve the position of order-sensitive linker options around archives. */
  size_t pos = 1, flag = 0;
  for (size_t i = 0; i <= n; i++) {
    while (flag < config->ld_count && config->ld_args[flag].before_input == i)
      args[pos++] = config->ld_args[flag++].value;
    if (i < n)
      args[pos++] = objects[i];
  }
  args[pos++] = "-latomic";
  args[pos++] = "-o";
  args[pos] = config->dry_run ? (char *)target : tmp;
  status = run_tool(config, args);
  if (config->dry_run)
    goto cleanup;
  if (status != 0) {
    unlink(tmp);
  } else if (commit_tool_temp(tmp, target, 0777) != 0) {
    status = 1;
  } else {
    status = 0;
  }
cleanup:
  for (size_t i = 0; i < n; i++)
    free(objects[i]);
  if (dir && !config->dry_run) {
    if (config->keep_temps)
      fprintf(stderr, "qcc: temporary files in %s\n", dir);
    else
      remove_dir_contents(dir);
  }
done:
  if (tmp && status != 0)
    unlink(tmp);
  free(tmp);
  free(dir);
  free(objects);
  free(args);
  free(needs);
  free(codes);
  return highest > status ? highest : status;
}

static int output_is_input(const Config *config) {
  const char *target = config->output;
#ifdef _WIN32
  char *out_path;
  size_t i;
  if (!target && config->mode == CONFIG_MODE_LINK)
    target = "a.out";
  if (!target || GetFileAttributesA(target) == INVALID_FILE_ATTRIBUTES)
    return 0;
  out_path = _fullpath(NULL, target, 0);
  if (!out_path)
    return 0;
  for (i = 0; i < config->input_count; i++) {
    char *in_path = _fullpath(NULL, config->inputs[i], 0);
    int same = in_path && _stricmp(in_path, out_path) == 0;
    free(in_path);
    if (same) {
      fprintf(stderr, "qcc: error: output '%s' is also an input file\n",
              target);
      free(out_path);
      return 1;
    }
  }
  free(out_path);
  return 0;
#else
  struct stat out, in;

  if (!target && config->mode == CONFIG_MODE_LINK)
    target = "a.out";
  if (!target || stat(target, &out) != 0)
    return 0;
  for (size_t i = 0; i < config->input_count; i++) {
    if (stat(config->inputs[i], &in) == 0 && in.st_dev == out.st_dev &&
        in.st_ino == out.st_ino) {
      fprintf(stderr, "qcc: error: output '%s' is also an input file\n",
              target);
      return 1;
    }
  }
  return 0;
#endif
}

int main(int argc, char **argv) {
  Config *config;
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
  case CONFIG_DUMP_VERSION:
    puts(QCC_VERSION);
    break;
  case CONFIG_HELP:
    config_help(stdout);
    if (config->verbose) {
      char *help[] = {"gcc", "-v", "--help", NULL};
      fflush(stdout);
      status = tool_run(help);
    }
    break;
  case CONFIG_HELP_SHORT:
    config_help_short(stdout);
    break;
  case CONFIG_VERSION:
    fprintf(config->verbose ? stderr : stdout, "qcc %s\n", QCC_VERSION);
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
    qcc_error_render(config->diagnostics_show_caret != 0);
    switch (config->diagnostics_color) {
    case CONFIG_DIAG_COLOR_ALWAYS:
      qcc_error_set_color_mode(QCC_ERROR_COLOR_ALWAYS);
      break;
    case CONFIG_DIAG_COLOR_NEVER:
      qcc_error_set_color_mode(QCC_ERROR_COLOR_NEVER);
      break;
    case CONFIG_DIAG_COLOR_AUTO:
    default:
      qcc_error_set_color_mode(QCC_ERROR_COLOR_AUTO);
      break;
    }
    if (config->host_query || config->host) {
      status = host_driver(config, argv);
      break;
    }
    if (output_is_input(config)) {
      status = 1;
      break;
    }
    if (config->verbose)
      fprintf(stderr, "qcc %s\n", QCC_VERSION);
    if (config->mode == CONFIG_MODE_LINK) {
      status = link_inputs(config);
      break;
    }
    if (config->jobs > 1 && config->input_count > 1 && !config->dry_run &&
        (config->mode == CONFIG_MODE_OBJECT ||
         config->mode == CONFIG_MODE_ASSEMBLY ||
         config->mode == CONFIG_MODE_SYNTAX)) {
      size_t n = config->input_count;
      unsigned char *selected = calloc(n, sizeof *selected);
      int *codes = calloc(n, sizeof *codes);
      if (!selected || !codes) {
        fprintf(stderr, "qcc: error: out of memory\n");
        free(selected);
        free(codes);
        status = 1;
        break;
      }
      memset(selected, 1, n);
      if (run_tasks_parallel(config, n, selected, compile_input_task, NULL,
                             codes) != 0) {
        status = 1;
      } else {
        for (i = 0; i < n; i++) {
          if (codes[i] > status)
            status = codes[i];
          if (status != 0 && !config->pass_exit_codes)
            break;
        }
      }
      free(selected);
      free(codes);
      break;
    }
    for (i = 0; i < config->input_count; i++) {
      int code = compile_file(config, config->inputs[i]);
      if (code > status)
        status = code;
      if (status != 0 && !config->pass_exit_codes)
        break; /* stop at the first failing input */
    }
    break;
  }

  config_release(config);
  logger_destroy();
  return status;
}
