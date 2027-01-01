#include "qcc/toolchain.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#ifndef X_OK
#define X_OK 0
#endif
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

static int program_on_path(const char *name) {
  const char *paths = getenv("PATH");
  if (!paths || strchr(name, '/')
#ifdef _WIN32
      || strchr(name, '\\')
#endif
  )
    return 0;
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
      return 0;
    snprintf(path, need, "%.*s/%s", len ? (int)len : 1, len ? dir : ".", name);
#ifdef _WIN32
    {
      char *exe = malloc(need + 4);
      if (exe) {
        snprintf(exe, need + 4, "%s.exe", path);
        if (!access(exe, X_OK)) {
          free(exe);
          free(path);
          return 1;
        }
        free(exe);
      }
    }
#endif
    int found = !access(path, X_OK);
    free(path);
    if (found)
      return 1;
    if (!dir[len])
      return 0;
    dir += len + 1;
  }
}

const char *tool_link_driver(const Config *config) {
  const char *override = getenv("QCC_LD");
  if (override && *override)
    return override;
  override = getenv("QCC_CC");
  if (override && *override)
    return override;
  if (config_windows_target(config)) {
#ifdef _WIN32
    if (program_on_path("clang"))
      return "clang";
    if (program_on_path("clang-cl"))
      return "clang-cl";
    return "clang";
#else
    return "x86_64-w64-mingw32-gcc";
#endif
  }
  return "cc";
}

#ifdef _WIN32
/* _spawnvp passes argument strings through as typed; quote arguments that
 * contain whitespace or quotes so the child CRT parses the same argv. */
static char *win_quote_arg(const char *arg) {
  if (!arg[0])
    return strdup("\"\"");
  if (!strpbrk(arg, " \t\n\v\""))
    return NULL;
  size_t len = strlen(arg);
  char *out = malloc(len * 2 + 3);
  if (!out)
    return NULL;
  size_t j = 0, backslashes = 0;
  out[j++] = '"';
  for (const char *p = arg; *p; p++) {
    if (*p == '\\') {
      backslashes++;
      continue;
    }
    if (*p == '"') {
      for (size_t k = 0; k < backslashes * 2 + 1; k++)
        out[j++] = '\\';
      backslashes = 0;
      out[j++] = '"';
      continue;
    }
    while (backslashes > 0) {
      out[j++] = '\\';
      backslashes--;
    }
    out[j++] = *p;
  }
  while (backslashes > 0) {
    out[j++] = '\\';
    out[j++] = '\\';
    backslashes--;
  }
  out[j++] = '"';
  out[j] = '\0';
  return out;
}
#endif

int tool_run(char *const argv[]) {
  if (!argv || !argv[0])
    return 1;
#ifdef _WIN32
  {
    size_t argc = 0;
    while (argv[argc])
      argc++;
    char **quoted = calloc(argc + 1, sizeof *quoted);
    if (!quoted) {
      fprintf(stderr, "qcc: error: out of memory\n");
      return 1;
    }
    quoted[0] = argv[0];
    for (size_t i = 1; i < argc; i++) {
      quoted[i] = win_quote_arg(argv[i]);
      if (!quoted[i])
        quoted[i] = argv[i];
    }
    intptr_t rc = _spawnvp(_P_WAIT, argv[0], (const char *const *)quoted);
    for (size_t i = 1; i < argc; i++) {
      if (quoted[i] != argv[i])
        free(quoted[i]);
    }
    free(quoted);
    if (rc < 0) {
      fprintf(stderr, "qcc: error: cannot run '%s': %s\n", argv[0],
              strerror(errno));
      return 1;
    }
    if (rc == 0)
      return 0;
    if (rc != 127)
      fprintf(stderr, "qcc: error: tool '%s' failed with status %d\n", argv[0],
              (int)rc);
    return rc > 0 ? (int)rc : 1;
  }
#else
  pid_t pid;
  int status;

  pid = fork();
  if (pid < 0) {
    fprintf(stderr, "qcc: error: cannot run '%s': %s\n", argv[0],
            strerror(errno));
    return 1;
  }
  if (pid == 0) {
    execvp(argv[0], argv);
    fprintf(stderr, "qcc: error: cannot run '%s': %s\n", argv[0],
            strerror(errno));
    fflush(stderr);
    _exit(127);
  }
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      fprintf(stderr, "qcc: error: wait for '%s' failed: %s\n", argv[0],
              strerror(errno));
      return 1;
    }
  }
  if (WIFEXITED(status)) {
    int code = WEXITSTATUS(status);
    if (code == 0)
      return 0;
    if (code != 127)
      fprintf(stderr, "qcc: error: tool '%s' failed with status %d\n", argv[0],
              code);
    return code > 0 ? code : 1;
  }
  if (WIFSIGNALED(status)) {
    fprintf(stderr, "qcc: error: tool '%s' terminated by signal %d\n", argv[0],
            WTERMSIG(status));
    return 128 + WTERMSIG(status);
  }
  return 1;
#endif
}
