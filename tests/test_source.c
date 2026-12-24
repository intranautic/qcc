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
  assert(source_phys_start(source, source->logical_size) == source->size);
  assert(source_phys_end(source, source->logical_size) == source->size);
  source_destroy(source);

  source = source_create_memory("empty.c", "", 0);
  assert(source != NULL);
  assert(source_translate(source) == 0);
  assert(source->logical_size == 1);
  assert(strcmp(source->logical, "\n") == 0);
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
  return 0;
}
