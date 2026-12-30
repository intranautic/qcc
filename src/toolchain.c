#include "qcc/toolchain.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

int tool_run(char *const argv[]) {
  if (!argv || !argv[0])
    return 1;
#ifdef _WIN32
  {
    intptr_t rc = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);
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
