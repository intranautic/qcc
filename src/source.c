#include "qcc/source.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

Source *source_create(const char *path) {
  FILE *file = fopen(path, "rb");
  if (!file)
    return 0;

  Source *source = calloc(1, sizeof *source);
  if (!source) {
    fclose(file);
    return 0;
  }
  source->is_ready = false;
  source->path = path;
  source->file = file;
  source->line = 1;
  return source;
}

int source_fill(Source *source) {
  char chunk[8192];
  char *contents = NULL;
  size_t size = 0;
  size_t capacity = 0;
  size_t count;

  if (!source)
    return 0;
  if (source->contents)
    return 1;
  if (!source->file)
    return 0;

  /* Source paths may name pipes or other non-seekable descriptors, as in
   * `qcc <(csmith)`, so read until EOF instead of trusting fseek/ftell. */
  while ((count = fread(chunk, 1, sizeof chunk, source->file)) > 0) {
    size_t needed;
    size_t next;
    char *grown;

    if (count > SIZE_MAX - size - 1) {
      free(contents);
      return 0;
    }
    needed = size + count + 1;
    if (needed > capacity) {
      next = capacity ? capacity : sizeof chunk;
      while (next < needed) {
        if (next > SIZE_MAX / 2) {
          next = needed;
          break;
        }
        next *= 2;
      }
      grown = realloc(contents, next);
      if (!grown) {
        free(contents);
        return 0;
      }
      contents = grown;
      capacity = next;
    }
    memcpy(contents + size, chunk, count);
    size += count;
  }
  if (ferror(source->file)) {
    free(contents);
    return 0;
  }
  if (!contents) {
    contents = calloc(1, 1);
    if (!contents)
      return 0;
  } else {
    contents[size] = '\0';
  }
  source->is_ready = true;
  source->contents = source->cursor = contents;
  source->size = size;
  return 1;
}

Source *source_create_memory(const char *path, const char *text,
                             size_t length) {
  Source *source = calloc(1, sizeof *source);
  if (!source)
    return NULL;
  source->is_ready = true;
  source->file = NULL;
  source->path = path;
  source->contents = malloc(length + 1);
  if (!source->contents) {
    free(source);
    return NULL;
  }
  memcpy(source->contents, text, length);
  source->contents[length] = '\0';
  source->cursor = source->contents;
  source->size = length;
  source->line = 1;
  return source;
}

void source_destroy(Source *source) {
  if (source) {
    if (source->file)
      fclose(source->file);
    free(source->contents);
    free(source->logical);
    free(source->phys_start);
    free(source->phys_end);
    free(source->line_starts);
    free(source->line_name);
    free(source);
  }
  return;
}

void source_dump(Source *source) {
  if (source) {
    printf("Source {\n\tpath: %s\n\tcursor: %s\n\tline: %d\n}\n", source->path,
           source->cursor, source->line);
  }
  return;
}

/*
 * Resolve a quoted #include operand (6.10.2p2): the header is searched in
 * the directory of the including file.  Without a directory component in
 * `includer_path` the operand names a file of the current directory, the
 * same place `includer_path` itself came from.
 */
char *source_resolve_quoted(const char *includer_path, const char *filename) {
  if (!filename)
    return NULL;
  if (filename[0] == '/') {
    size_t n = strlen(filename) + 1;
    char *absolute = malloc(n);
    if (!absolute)
      return NULL;
    memcpy(absolute, filename, n);
    return absolute;
  }

  const char *slash = NULL;
  if (includer_path)
    slash = strrchr(includer_path, '/');
  size_t dir = slash ? (size_t)(slash - includer_path) + 1 : 0;

  char *path = malloc(dir + strlen(filename) + 1);
  if (!path)
    return NULL;
  if (dir > 0)
    memcpy(path, includer_path, dir);
  strcpy(path + dir, filename);
  return path;
}

/* --- C99 5.1.1.2 phases 1 and 2 --- */

/* third character of a trigraph -> its replacement, 0 when not a trigraph */
static char source_trigraph(char c) {
  switch (c) {
  case '=':
    return '#';
  case '(':
    return '[';
  case '/':
    return '\\';
  case ')':
    return ']';
  case '\'':
    return '^';
  case '<':
    return '{';
  case '!':
    return '|';
  case '>':
    return '}';
  case '-':
    return '~';
  default:
    return 0;
  }
}

/* index the physical line starts so offsets map back to line/column */
static int source_index_lines(Source *source) {
  size_t n = source->size;
  size_t *starts = malloc((n + 2) * sizeof(size_t));
  if (!starts)
    return -1;

  size_t count = 0;
  starts[count++] = 0;
  for (size_t i = 0; i < n;) {
    char c = source->contents[i];
    if (c == '\r') {
      i += (i + 1 < n && source->contents[i + 1] == '\n') ? 2 : 1;
      starts[count++] = i;
    } else if (c == '\n') {
      i += 1;
      starts[count++] = i;
    } else {
      i += 1;
    }
  }

  source->line_starts = starts;
  source->line_count = count;
  return 0;
}

int source_translate(Source *source) {
  if (!source || !source->contents)
    return -1;
  if (source->logical)
    return 0; /* already translated */

  size_t n = source->size;

  /* stage: line endings normalized and trigraphs replaced, splices still in */
  char *stage = malloc(n + 2);
  size_t *stage_start = malloc((n + 2) * sizeof(size_t));
  size_t *stage_end = malloc((n + 2) * sizeof(size_t));
  if (!stage || !stage_start || !stage_end) {
    free(stage);
    free(stage_start);
    free(stage_end);
    return -1;
  }

  size_t len = 0;
  for (size_t i = 0; i < n;) {
    char c = source->contents[i];

    /* phase 1: trigraph replacement, greedy and left to right */
    if (c == '?' && i + 2 < n && source->contents[i + 1] == '?') {
      char replaced = source_trigraph(source->contents[i + 2]);
      if (replaced) {
        stage[len] = replaced;
        stage_start[len] = i;
        stage_end[len] = i + 3;
        len++;
        i += 3;
        continue;
      }
    }

    /* phase 1: line ending normalization, CRLF and lone CR become LF */
    if (c == '\r') {
      size_t width = (i + 1 < n && source->contents[i + 1] == '\n') ? 2 : 1;
      stage[len] = '\n';
      stage_start[len] = i;
      stage_end[len] = i + width;
      len++;
      i += width;
      continue;
    }

    stage[len] = c;
    stage_start[len] = i;
    stage_end[len] = i + 1;
    len++;
    i += 1;
  }

  char *logical = malloc(len + 2);
  size_t *phys_start = malloc((len + 2) * sizeof(size_t));
  size_t *phys_end = malloc((len + 2) * sizeof(size_t));
  if (!logical || !phys_start || !phys_end) {
    free(stage);
    free(stage_start);
    free(stage_end);
    free(logical);
    free(phys_start);
    free(phys_end);
    return -1;
  }

  /* phase 2: delete every backslash-newline splice, once, left to right */
  size_t out = 0;
  for (size_t i = 0; i < len;) {
    if (stage[i] == '\\' && i + 1 < len && stage[i + 1] == '\n') {
      i += 2;
      continue;
    }
    logical[out] = stage[i];
    phys_start[out] = stage_start[i];
    phys_end[out] = stage_end[i];
    out++;
    i += 1;
  }

  /* a non-empty source file ends in a new-line character (C99 5.1.1.2) */
  if (out == 0 || logical[out - 1] != '\n') {
    logical[out] = '\n';
    phys_start[out] = n;
    phys_end[out] = n;
    out++;
  }

  logical[out] = '\0';
  phys_start[out] = n;
  phys_end[out] = n;

  free(stage);
  free(stage_start);
  free(stage_end);

  source->logical = logical;
  source->logical_size = out;
  source->phys_start = phys_start;
  source->phys_end = phys_end;

  return source_index_lines(source);
}

void source_position(Source *source, size_t offset, int *line, int *column) {
  int found_line = 1;
  int found_column = 1;

  if (source && source->line_starts && source->line_count) {
    size_t low = 0;
    size_t high = source->line_count - 1;
    while (low < high) {
      size_t mid = low + (high - low + 1) / 2;
      if (source->line_starts[mid] <= offset)
        low = mid;
      else
        high = mid - 1;
    }
    found_line = (int)low + 1;
    found_column = (int)(offset - source->line_starts[low]) + 1;
  }

  if (line)
    *line = found_line;
  if (column)
    *column = found_column;
  return;
}

size_t source_phys_start(Source *source, size_t logical) {
  if (!source)
    return 0;
  if (logical >= source->logical_size)
    return source->size;
  return source->phys_start[logical];
}

size_t source_phys_end(Source *source, size_t logical) {
  if (!source)
    return 0;
  if (logical >= source->logical_size)
    return source->size;
  return source->phys_end[logical];
}
