/* Expose the XSI pseudo-terminal helpers (posix_openpt and friends). */
#define _XOPEN_SOURCE 700

#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "qcc/color.h"
#include "qcc/error.h"
#include "qcc/source.h"
#include "qcc/token.h"

/*
 * Unit tests for the located-diagnostic helpers in src/error.c: the
 * default single-line output, the opt-in source-context rendering and
 * the color gating around it.
 *
 * stderr is captured by redirecting fd 2 to a scratch file; the color-on
 * case runs on a real pty so isatty(2) holds.  Every expectation is a
 * byte-exact comparison, and asserts stay outside the capture window.
 * stdout is captured for the whole run: no case may write to it.
 */

static const char fixture[] = "int main(void) {\n  return x;\n}\n";
static const char tab_fixture[] = "\tint x;\n";

static char main_path[] = "/tmp/qcc_test_error_main_XXXXXX";
static char tab_path[] = "/tmp/qcc_test_error_tab_XXXXXX";
static char empty_path[] = "/tmp/qcc_test_error_empty_XXXXXX";
static char capture_path[] = "/tmp/qcc_test_error_capture_XXXXXX";
static char stdout_path[] = "/tmp/qcc_test_error_stdout_XXXXXX";

static int saved_stderr = -1;
static int saved_stdout = -1;

/* redirect stderr to the capture file */
static void capture_begin(void) {
  fflush(stderr);
  if (saved_stderr < 0)
    saved_stderr = dup(fileno(stderr));
  assert(saved_stderr >= 0);
  assert(freopen(capture_path, "wb", stderr) == stderr);
}

/* restore stderr and return the captured bytes, NUL terminated */
static char* capture_end(void) {
  FILE* file;
  char* text;
  long length;

  fflush(stderr);
  assert(dup2(saved_stderr, fileno(stderr)) == fileno(stderr));
  file = fopen(capture_path, "rb");
  assert(file);
  assert(fseek(file, 0, SEEK_END) == 0);
  length = ftell(file);
  assert(length >= 0);
  rewind(file);
  text = malloc((size_t)length + 1);
  assert(text);
  if (length > 0)
    assert(fread(text, (size_t)length, 1, file) == 1);
  text[length] = '\0';
  fclose(file);
  return text;
}

/* length of a file in bytes, or -1 when it cannot be read */
static long file_length(const char* path) {
  FILE* file;
  long length;

  file = fopen(path, "rb");
  if (!file)
    return -1;
  if (fseek(file, 0, SEEK_END) != 0) {
    fclose(file);
    return -1;
  }
  length = ftell(file);
  fclose(file);
  return length;
}

/* write a fixture and return a translated Source over it */
static Source* make_source(const char* path, const char* text, size_t length) {
  FILE* file;
  Source* source;

  file = fopen(path, "wb");
  assert(file);
  assert(fwrite(text, 1, length, file) == length);
  fclose(file);
  source = source_create(path);
  assert(source);
  assert(source_fill(source) == 1);
  assert(source_translate(source) == 0);
  return source;
}

/* the case run with stderr on the pty */
static Source* pty_source;

static void pty_body(void) {
  qcc_error_source(pty_source, 2, 10, "color me");
}

/* run `body` with fd 2 on a pty; returns the malloc'd pty output */
static char* run_on_pty(void (*body)(void)) {
  int master;
  int slave;
  int saved;
  int written;
  char name[128];
  char* text;
  size_t used = 0;
  ssize_t got;
  struct termios raw;

  master = posix_openpt(O_RDWR | O_NOCTTY);
  assert(master >= 0);
  assert(grantpt(master) == 0);
  assert(unlockpt(master) == 0);
  written = snprintf(name, sizeof(name), "%s", ptsname(master));
  assert(written >= 0 && (size_t)written < sizeof(name));
  slave = open(name, O_RDWR);
  assert(slave >= 0);
  /* keep the line raw so '\n' is not turned into CRLF on the way out */
  assert(tcgetattr(slave, &raw) == 0);
  raw.c_oflag &= ~(tcflag_t)OPOST;
  assert(tcsetattr(slave, TCSANOW, &raw) == 0);

  fflush(stderr);
  saved = dup(2);
  assert(saved >= 0);
  assert(dup2(slave, 2) == 2);
  body();
  fflush(stderr);
  assert(dup2(saved, 2) == 2);

  /*
   * Drain the master while the slave end is still open: once every
   * slave descriptor is closed, reads on the master fail with EIO on
   * Linux even when data is queued.
   */
  text = malloc(4096);
  assert(text);
  for (;;) {
    struct pollfd pfd;
    int ready;

    pfd.fd = master;
    pfd.events = POLLIN;
    pfd.revents = 0;
    ready = poll(&pfd, 1, 250);
    assert(ready >= 0);
    if (ready == 0)
      break;
    got = read(master, text + used, 4096 - used - 1);
    assert(got >= 0);
    if (got == 0)
      break;
    used += (size_t)got;
    if (used + 1 >= 4096)
      break;
  }
  close(slave);
  close(saved);
  close(master);
  text[used] = '\0';
  return text;
}

int main(void) {
  Source* source;
  Source* tab_source;
  Token token;
  char* text;
  char expected[512];
  int status;

  assert(mkstemp(main_path) >= 0);
  assert(mkstemp(tab_path) >= 0);
  assert(mkstemp(empty_path) >= 0);
  assert(mkstemp(capture_path) >= 0);
  assert(mkstemp(stdout_path) >= 0);
  unlink(capture_path);
  unlink(stdout_path);

  source = make_source(main_path, fixture, sizeof(fixture) - 1);
  tab_source = make_source(tab_path, tab_fixture, sizeof(tab_fixture) - 1);

  /* watch stdout for the whole run: nothing may be written to it */
  fflush(stdout);
  saved_stdout = dup(fileno(stdout));
  assert(saved_stdout >= 0);
  assert(freopen(stdout_path, "wb", stdout) == stdout);

  /* default: rendering off, exactly one line */
  assert(!qcc_error_render_enabled());
  capture_begin();
  status = qcc_error_source(source, 2, 10, "boom %d", 7);
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:10: error: boom 7\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* enabled: source line and caret follow the unchanged first line;
     stderr is a file here, so color stays off even with a color TERM */
  qcc_error_render(true);
  assert(qcc_error_render_enabled());
  assert(setenv("TERM", "xterm-256color", 1) == 0);
  unsetenv("NO_COLOR");
  capture_begin();
  status = qcc_error_source(source, 2, 10, "boom");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: boom\n  return x;\n         ^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* a token with a physical span gets an underline over the span */
  memset(&token, 0, sizeof(token));
  token.kind = TOKEN_PP_IDENTIFIER;
  token.line = 2;
  token.column = 3;
  token.phys_start = 19;
  token.phys_end = 25;
  token.origin = source;
  capture_begin();
  status = qcc_error_token(NULL, &token, "bad return");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:2:3: error: bad return\n  return x;\n  ^~~~~~\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* tabs in the source line expand so the caret stays aligned */
  capture_begin();
  status = qcc_error_source(tab_source, 1, 6, "tab");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:1:6: error: tab\n        int x;\n            ^\n", tab_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* an explicit path with no Source renders the line read from disk */
  capture_begin();
  status = qcc_error_at(main_path, 2, 3, "disk");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:2:3: error: disk\n  return x;\n  ^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* on a terminal the caret line is colored */
  pty_source = source;
  text = run_on_pty(pty_body);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: color me\n  return x;\n%s         ^%s\n",
           main_path, BRED, COLOR_RESET);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* NO_COLOR of any value keeps the caret plain on a terminal */
  assert(setenv("NO_COLOR", "1", 1) == 0);
  text = run_on_pty(pty_body);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: color me\n  return x;\n         ^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* so does a dumb terminal */
  assert(unsetenv("NO_COLOR") == 0);
  assert(setenv("TERM", "dumb", 1) == 0);
  text = run_on_pty(pty_body);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* an explicit always mode colors even off a terminal and over NO_COLOR */
  assert(setenv("NO_COLOR", "1", 1) == 0);
  qcc_error_set_color_mode(QCC_ERROR_COLOR_ALWAYS);
  capture_begin();
  status = qcc_error_source(source, 2, 10, "forced");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: forced\n  return x;\n%s         ^%s\n",
           main_path, BRED, COLOR_RESET);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* explicit never mode disables color even on a terminal */
  assert(unsetenv("NO_COLOR") == 0);
  assert(setenv("TERM", "xterm-256color", 1) == 0);
  qcc_error_set_color_mode(QCC_ERROR_COLOR_NEVER);
  text = run_on_pty(pty_body);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: color me\n  return x;\n         ^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);
  qcc_error_set_color_mode(QCC_ERROR_COLOR_AUTO);

  /* #line renames and shifts the reported line, but rendering still maps
     back to the physical source line and token span */
  source->line_name = strdup("renamed.c");
  assert(source->line_name);
  source->line_delta = 98;
  memset(&token, 0, sizeof(token));
  token.kind = TOKEN_PP_IDENTIFIER;
  token.line = 100;
  token.column = 3;
  token.phys_start = 19;
  token.phys_end = 25;
  token.origin = source;
  capture_begin();
  status = qcc_error_token(NULL, &token, "renamed token");
  text = capture_end();
  assert(status == 1);
  assert(strcmp(text,
                "renamed.c:100:3: error: renamed token\n"
                "  return x;\n  ^~~~~~\n") == 0);
  free(text);

  capture_begin();
  status = qcc_error_source(source, 100, 10, "renamed source");
  text = capture_end();
  assert(status == 1);
  assert(strcmp(text,
                "renamed.c:100:10: error: renamed source\n"
                "  return x;\n         ^\n") == 0);
  free(text);

  /* source_error takes a physical position and applies the same mapping */
  capture_begin();
  status = source_error(source, 2, 10, "physical %d", 7);
  text = capture_end();
  assert(status == 1);
  assert(strcmp(text,
                "renamed.c:100:10: error: physical 7\n"
                "  return x;\n         ^\n") == 0);
  free(text);

  free(source->line_name);
  source->line_name = NULL;
  source->line_delta = 0;

  /* malformed positions degrade to the unchanged single line */
  capture_begin();
  status = qcc_error_source(source, 2, 999, "wide");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:999: error: wide\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  capture_begin();
  status = qcc_error_source(source, 9, 1, "far");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:9:1: error: far\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  capture_begin();
  status = qcc_error_source(source, 0, 1, "zero line");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:0:1: error: zero line\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  capture_begin();
  status = qcc_error_source(source, 1, 0, "zero column");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:1:0: error: zero column\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* a missing Source falls back to the anonymous location */
  capture_begin();
  status = qcc_error_source(NULL, 1, 1, "nada");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "<unknown>:1:1: error: nada\n");
  assert(strcmp(text, expected) == 0);
  free(text);

  /* an unreadable file leaves just the location line */
  capture_begin();
  status = qcc_error_at("no/such/file.c", 1, 1, "missing");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "no/such/file.c:1:1: error: missing\n");
  assert(strcmp(text, expected) == 0);
  free(text);

  /* so does a path that is not a regular file */
  capture_begin();
  status = qcc_error_at("/tmp", 1, 1, "dir");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "/tmp:1:1: error: dir\n");
  assert(strcmp(text, expected) == 0);
  free(text);

  /* an empty file has no first line to show */
  capture_begin();
  status = qcc_error_at(empty_path, 1, 1, "empty");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:1:1: error: empty\n", empty_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* a token whose column disagrees with its span drops the underline */
  memset(&token, 0, sizeof(token));
  token.kind = TOKEN_PP_IDENTIFIER;
  token.line = 2;
  token.column = 99;
  token.phys_start = 19;
  token.phys_end = 25;
  token.origin = source;
  capture_begin();
  status = qcc_error_token(NULL, &token, "mismatch");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:99: error: mismatch\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* the EOF position lands past the last line: single line only */
  capture_begin();
  status = qcc_error_eof(source, "eof");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:4:1: error: eof\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* two diagnostics in a row: each call emits exactly its own block,
     never a second diagnostic and never leftover state */
  capture_begin();
  status = qcc_error_source(source, 2, 10, "first");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:2:10: error: first\n  return x;\n         ^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  capture_begin();
  status = qcc_error_source(source, 3, 1, "second");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected),
           "%s:3:1: error: second\n}\n^\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* rendering turns back off */
  qcc_error_render(false);
  assert(!qcc_error_render_enabled());
  capture_begin();
  status = qcc_error_source(source, 2, 10, "off again");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:10: error: off again\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* every entry point stays single-line with rendering off */
  capture_begin();
  status = qcc_error_at(main_path, 2, 3, "at off");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:3: error: at off\n", main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  memset(&token, 0, sizeof(token));
  token.kind = TOKEN_PP_IDENTIFIER;
  token.line = 2;
  token.column = 3;
  token.phys_start = 19;
  token.phys_end = 25;
  token.origin = source;
  capture_begin();
  status = qcc_error_token(NULL, &token, "token off");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:2:3: error: token off\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  capture_begin();
  status = qcc_error_eof(source, "eof off");
  text = capture_end();
  assert(status == 1);
  snprintf(expected, sizeof(expected), "%s:4:1: error: eof off\n",
           main_path);
  assert(strcmp(text, expected) == 0);
  free(text);

  /* nothing was written to stdout along the way */
  fflush(stdout);
  assert(dup2(saved_stdout, fileno(stdout)) == fileno(stdout));
  close(saved_stdout);
  assert(file_length(stdout_path) == 0);

  source_destroy(source);
  source_destroy(tab_source);
  unlink(main_path);
  unlink(tab_path);
  unlink(empty_path);
  return 0;
}
