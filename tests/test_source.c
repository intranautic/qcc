#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qcc/source.h"

static char* capture_stderr(int (*fn)(void)) {
  FILE* file = tmpfile();
  int saved;
  long length;
  char* text;

  assert(file != NULL);
  fflush(stderr);
  saved = dup(fileno(stderr));
  assert(saved >= 0);
  assert(dup2(fileno(file), fileno(stderr)) == fileno(stderr));
  assert(fn() == 1);
  fflush(stderr);
  assert(dup2(saved, fileno(stderr)) == fileno(stderr));
  close(saved);

  assert(fseek(file, 0, SEEK_END) == 0);
  length = ftell(file);
  assert(length >= 0);
  rewind(file);
  text = malloc((size_t)length + 1);
  assert(text != NULL);
  if (length > 0)
    assert(fread(text, (size_t)length, 1, file) == 1);
  text[length] = '\0';
  fclose(file);
  return text;
}

static int diagnostic(void) {
  return source_error(NULL, 2, 3, "boom %d", 7);
}

static Source* source_from_temp(const char *data, size_t length) {
  char path[] = "/tmp/qcc_test_source_XXXXXX";
  int fd = mkstemp(path);
  FILE *out;
  Source *source;
  assert(fd >= 0);
  out = fdopen(fd, "wb");
  assert(out != NULL);
  if (length > 0)
    assert(fwrite(data, 1, length, out) == length);
  fclose(out);
  source = source_create(path);
  unlink(path);
  return source;
}

int main(void) {
  const char* crlf = "int x;\r\nint y;\n";
  /* "??=" is written "?\x3f=" so the bytes reach source_translate: cc
     -std=c99 processes trigraphs in the literal itself and would turn a
     plain "??=" into "#" before the compiler sees it as data. */
  const char* spliced = "a\\\nb ?\x3f= c";
  Source* source;
  char* path;
  char* text;
  int line = 0;
  int column = 0;

  assert(source_create("/definitely/missing/qcc_source.c") == NULL);

  source = source_create_memory("virt.c", crlf, strlen(crlf));
  assert(source != NULL);
  assert(source->is_ready);
  assert(source->size == strlen(crlf));
  assert(source_translate(source) == 0);
  assert(source_translate(source) == 0);
  assert(source->logical != NULL);
  assert(strcmp(source->logical, "int x;\nint y;\n") == 0);
  assert(source->logical_size == strlen("int x;\nint y;\n"));

  source_position(source, 0, &line, &column);
  assert(line == 1 && column == 1);
  source_position(source, 5, &line, &column);
  assert(line == 1 && column == 6);
  source_position(source, 8, &line, &column);
  assert(line == 2 && column == 1);
  source_position(source, 13, &line, &column);
  assert(line == 2 && column == 6);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 1);
  assert(source_phys_start(source, 6) == 6); /* CRLF collapse */
  assert(source_phys_end(source, 6) == 8);
  assert(source_phys_start(source, 7) == 8);
  assert(source_phys_end(source, 7) == 9);
  assert(source_phys_start(source, 13) == 14);
  assert(source_phys_end(source, 13) == 15);
  assert(source->span_count == 1);
  assert(source_phys_start(source, source->logical_size) == source->size);
  assert(source_phys_end(source, source->logical_size) == source->size);
  source_destroy(source);

  source = source_create_memory("splice.c", spliced, strlen(spliced));
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "ab # c\n") == 0);
  assert(source->logical_size == strlen("ab # c\n"));
  source_position(source, 3, &line, &column);
  assert(line == 2 && column == 1);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 1);
  assert(source_phys_start(source, 1) == 3); /* first char after the splice */
  assert(source_phys_end(source, 1) == 4);
  assert(source_phys_start(source, 3) == 5); /* ??= trigraph, width 3 */
  assert(source_phys_end(source, 3) == 8);
  assert(source_phys_start(source, 6) == 10); /* appended newline */
  assert(source_phys_end(source, 6) == 10);
  assert(source->span_count == 3);
  assert(source_phys_start(source, source->logical_size) == source->size);
  assert(source_phys_end(source, source->logical_size) == source->size);
  source_destroy(source);

  source = source_create_memory("lines.c", "a\r\nb\rc\nd", 8);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->line_count == 4);
  source_position(source, 3, &line, &column);
  assert(line == 2 && column == 1);
  source_position(source, 5, &line, &column);
  assert(line == 3 && column == 1);
  source_position(source, 7, &line, &column);
  assert(line == 4 && column == 1);
  source_destroy(source);

  source = source_create_memory("oneline.c", "abc", 3);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->line_count == 1);
  source_position(source, 2, &line, &column);
  assert(line == 1 && column == 3);
  source_destroy(source);

  source = source_create_memory("empty.c", "", 0);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->logical_size == 1);
  assert(strcmp(source->logical, "\n") == 0);
  source_destroy(source);

  /* clean file: logical borrows contents, zero checkpoints */
  source = source_create_memory("clean.c", "int main(void) { return 0; }\n",
                                strlen("int main(void) { return 0; }\n"));
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->logical == source->contents);
  assert(source->logical_borrowed);
  assert(source->span_count == 0);
  assert(source->logical_size == source->size);
  assert(source_phys_start(source, 5) == 5);
  assert(source_phys_end(source, 5) == 6);
  assert(source_phys_start(source, source->logical_size) == source->size);
  assert(source_translate(source) == 0); /* idempotent, still borrowed */
  assert(source->logical == source->contents && source->logical_borrowed);
  source_destroy(source);

  /* '?' present but no trigraph: still no edits, still borrowed */
  source = source_create_memory("ternary.c", "int x = a ? b : c;\n",
                                strlen("int x = a ? b : c;\n"));
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->logical == source->contents);
  assert(source->logical_borrowed);
  assert(source->span_count == 0);
  source_destroy(source);

  /* "?\x3f/" is a trigraph backslash; backslash + newline splices to
     nothing.  The trigraph itself is spelled with hex escapes so the
     compiler does not process it inside the literal. */
  source = source_create_memory("tgsplice.c", "\x3f\x3f/\n", 4);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "\n") == 0);
  assert(source->logical_size == 1);
  assert(source_phys_start(source, 0) == 4);
  assert(source_phys_end(source, 0) == 4);
  assert(source_phys_start(source, 1) == 4); /* sentinel */
  assert(source->span_count == 1);
  source_destroy(source);

  /* backslash + CRLF: both vanish; appended newline checkpoint */
  source = source_create_memory("crlfsplice.c", "a\\\r\nb", 5);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "ab\n") == 0);
  assert(source->logical_size == 3);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 1);
  assert(source_phys_start(source, 1) == 4);
  assert(source_phys_end(source, 1) == 5);
  assert(source_phys_start(source, 2) == 5);
  assert(source_phys_end(source, 2) == 5);
  assert(source->span_count == 2);
  source_position(source, 4, &line, &column);
  assert(line == 2 && column == 1);
  source_destroy(source);

  /* trailing backslash at EOF: emitted, then appended newline */
  source = source_create_memory("eofbackslash.c", "a\\", 2);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "a\\\n") == 0);
  assert(source->logical_size == 3);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 1);
  assert(source_phys_start(source, 1) == 1);
  assert(source_phys_end(source, 1) == 2);
  assert(source_phys_start(source, 2) == 2); /* appended newline */
  assert(source_phys_end(source, 2) == 2);
  assert(source_phys_start(source, 3) == 2); /* sentinel */
  assert(source_phys_end(source, 3) == 2);
  assert(source->span_count == 1);
  source_destroy(source);

  /* NUL bytes pass through; size-driven, never strlen */
  source = source_create_memory("nul.c", "a\0b\n", 4);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->logical_size == 4);
  assert(memcmp(source->logical, "a\0b\n", 4) == 0);
  assert(source->logical == source->contents);
  assert(source_phys_start(source, 1) == 1);
  assert(source_phys_end(source, 1) == 2);
  source_destroy(source);

  /* incomplete trigraph at EOF: no over-read, plain '?' chars */
  source = source_create_memory("partial.c", "a??", 3);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "a??\n") == 0);
  assert(source->logical_size == 4);
  assert(source_phys_start(source, 2) == 2);
  assert(source_phys_end(source, 2) == 3);
  assert(source_phys_start(source, 3) == 3); /* appended newline */
  assert(source_phys_end(source, 3) == 3);
  assert(source->span_count == 1);
  source_destroy(source);

  /* two '?' at EOF: no third char, so no trigraph, appended newline */
  source = source_create_memory("loneqq.c", "??", 2);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "??\n") == 0);
  assert(source->logical_size == 3);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 1);
  assert(source_phys_start(source, 1) == 1);
  assert(source_phys_end(source, 1) == 2);
  assert(source_phys_start(source, 2) == 2); /* appended newline */
  assert(source_phys_end(source, 2) == 2);
  assert(source->span_count == 1);
  source_destroy(source);

  /* trigraph exactly at the last three bytes ("\x3f\x3f=" = "??=") */
  source = source_create_memory("tglast.c", "\x3f\x3f=", 3);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(strcmp(source->logical, "#\n") == 0);
  assert(source->logical_size == 2);
  assert(source_phys_start(source, 0) == 0);
  assert(source_phys_end(source, 0) == 3);
  assert(source_phys_start(source, 1) == 3);
  assert(source_phys_end(source, 1) == 3);
  assert(source->span_count == 2);
  source_destroy(source);

  path = source_resolve_quoted("dir/sub/file.c", "header.h");
  assert(path != NULL);
  assert(strcmp(path, "dir/sub/header.h") == 0);
  free(path);

  path = source_resolve_quoted("file.c", "header.h");
  assert(path != NULL);
  assert(strcmp(path, "header.h") == 0);
  free(path);

  path = source_resolve_quoted(NULL, "header.h");
  assert(path != NULL);
  assert(strcmp(path, "header.h") == 0);
  free(path);

  assert(source_resolve_quoted("file.c", NULL) == NULL);

  text = capture_stderr(diagnostic);
  assert(strcmp(text, "<unknown>:2:3: error: boom 7\n") == 0);
  free(text);

  assert(source_translate(NULL) == -1);
  {
    int fds[2];
    const char* piped = "int main(void) { return 0; }\n";
    size_t length = strlen(piped);
    char fdpath[64];
    assert(pipe(fds) == 0);
    assert(write(fds[1], piped, length) == (ssize_t)length);
    close(fds[1]);
    snprintf(fdpath, sizeof fdpath, "/dev/fd/%d", fds[0]);
    source = source_create(fdpath);
    assert(source != NULL);
    assert(source_fill(source) == 1);
    assert(source->size == length);
    assert(memcmp(source->contents, piped, length) == 0);
    source_destroy(source);
    close(fds[0]);
  }

  /* regular file: exact-size read, contents byte-identical */
  {
    size_t big = 100000;
    char *pattern = malloc(big);
    for (size_t i = 0; i < big - 1; i++)
      pattern[i] = (char)('a' + i % 26);
    pattern[big - 1] = '\n';
    source = source_from_temp(pattern, big);
    assert(source != NULL);
    assert(source_fill(source) == 1);
    assert(source->is_ready);
    assert(source->size == big);
    assert(memcmp(source->contents, pattern, big) == 0);
    assert(source_translate(source) == 0);
    assert(source->logical_borrowed); /* pattern has no '?', '\\', '\r' */
    assert(source->logical_size == big);
    source_destroy(source);
    free(pattern);
  }

  /* empty regular file */
  source = source_from_temp("", 0);
  assert(source != NULL);
  assert(source_fill(source) == 1);
  assert(source->size == 0);
  assert(source->contents[0] == '\0');
  source_destroy(source);

  /* large generated file: fill + translate at ~3.5 MB */
  {
    enum { LINES = 100000 };
    size_t cap = (size_t)LINES * 40;
    char *text = malloc(cap);
    size_t len = 0;
    for (int i = 0; i < LINES; i++)
      len += (size_t)snprintf(text + len, cap - len,
                              "int f%d(void) { return %d; }\n", i, i);
    source = source_from_temp(text, len);
    assert(source != NULL);
    assert(source_fill(source) == 1);
    assert(source->size == len);
    assert(source_translate(source) == 0);
    assert(source->logical_borrowed);
    assert(source->logical_size == len);
    source_destroy(source);
    free(text);
  }
  return 0;
}
