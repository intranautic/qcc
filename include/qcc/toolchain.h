#ifndef TOOLCHAIN_H_
#define TOOLCHAIN_H_

#include "qcc/config.h"

/*
 * Run a tool without a shell using fork + execvp (or _spawnvp on Windows) and
 * wait for it.  Returns 0 on a zero exit status and a positive status on any
 * failure.  A missing executable is reported as
 * "qcc: error: cannot run '<tool>': <reason>".
 */
int tool_run(char *const argv[]);

/*
 * Choose the linker driver for the configured target and host.  QCC_LD (then
 * QCC_CC) overrides the default.  Windows targets prefer clang on a Windows
 * host, fall back to clang-cl, and use the mingw cross driver on POSIX hosts;
 * SysV targets use cc.  The returned string is either an environment value or
 * a string literal and must not be freed.
 */
const char *tool_link_driver(const Config *config);

#endif /* TOOLCHAIN_H_ */
