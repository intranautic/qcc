#ifndef TOOLCHAIN_H_
#define TOOLCHAIN_H_

/*
 * Run a tool without a shell using fork + execvp and wait for it.  Returns 0
 * on a zero exit status and a positive status on any failure.  A missing
 * executable is reported as "qcc: error: cannot run '<tool>': <reason>".
 */
int tool_run(char *const argv[]);

#endif /* TOOLCHAIN_H_ */
