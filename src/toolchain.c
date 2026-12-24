#include "qcc/toolchain.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int tool_run(char *const argv[]) {
  pid_t pid;
  int status;

  if (!argv || !argv[0])
    return 1;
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
}
