#include "qcc/source.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "qcc/win_compat.h"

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
  enum { CHUNK = 8192 };
  char *contents = NULL;
  size_t size = 0;
  size_t capacity = 0;
  size_t count;
  struct stat st;
  bool done = false;

  if (!source)
    return 0;
  if (source->contents)
    return 1;
  if (!source->file)
    return 0;

  /* Regular files name their size up front, so trust st_size for a single
   * allocation and probe one byte past it to catch files that grew since.
   * Source paths may also name pipes or other non-seekable descriptors,
   * as in `qcc <(csmith)`, so otherwise read until EOF. */
  if (fstat(fileno(source->file), &st) == 0 && S_ISREG(st.st_mode) &&
      (uintmax_t)st.st_size < SIZE_MAX) {
    size_t want = (size_t)st.st_size;
    contents = malloc(want + 1);
    if (!contents)
      return 0;
    capacity = want + 1;
    size = fread(contents, 1, want, source->file);
    if (size < want) {
      done = true; /* short read: EOF or error */
    } else {
      count = fread(contents + size, 1, 1, source->file);
      if (count == 0)
        done = true; /* st_size was exact */
      else
        size += 1; /* file grew; drain the rest below */
    }
  }
  if (!done) {
    for (;;) {
      size_t needed;
      size_t next;
      size_t room;
      char *grown;

      if (size > SIZE_MAX - CHUNK - 1) {
        free(contents);
        return 0;
      }
      needed = size + CHUNK + 1; /* a full chunk plus the NUL */
      if (needed > capacity) {
        next = capacity ? capacity : CHUNK;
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
      room = capacity - size - 1;
      count = fread(contents + size, 1, room, source->file);
      if (count > SIZE_MAX - size - 1) {
        free(contents);
        return 0;
      }
      size += count;
      if (count < room)
        break;
    }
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
    if (!source->logical_borrowed)
      free(source->logical);
    free(source->spans);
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

  /* pass 1: count terminators, CRLF and lone CR each count once */
  size_t count = 1;
  for (size_t i = 0; i < n;) {
    char c = source->contents[i];
    if (c == '\r') {
      i += (i + 1 < n && source->contents[i + 1] == '\n') ? 2 : 1;
      count++;
    } else if (c == '\n') {
      i += 1;
      count++;
    } else {
      i += 1;
    }
  }

  /* pass 2: fill exactly count entries */
  size_t *starts = malloc(count * sizeof(size_t));
  if (!starts)
    return -1;

  size_t used = 0;
  starts[used++] = 0;
  for (size_t i = 0; i < n;) {
    char c = source->contents[i];
    if (c == '\r') {
      i += (i + 1 < n && source->contents[i + 1] == '\n') ? 2 : 1;
      starts[used++] = i;
    } else if (c == '\n') {
      i += 1;
      starts[used++] = i;
    } else {
      i += 1;
    }
  }

  source->line_starts = starts;
  source->line_count = used;
  return 0;
}

/* append one logical character, recording a checkpoint whenever the
   logical-to-physical mapping deviates from its continuation rule */
static int source_emit(SourceSpan **spans, size_t *span_count,
                       size_t *span_cap, char *buf, size_t *out, char c,
                       size_t phys_start, size_t phys_end) {
  size_t predicted_start;
  size_t predicted_end;

  if (*span_count == 0) {
    predicted_start = *out;
    predicted_end = *out + 1;
  } else {
    const SourceSpan *last = &(*spans)[*span_count - 1];
    predicted_start = last->phys_end + (*out - last->logical - 1);
    predicted_end = predicted_start + 1;
  }

  if (phys_start != predicted_start || phys_end != predicted_end) {
    if (*span_count == *span_cap) {
      size_t needed = *span_count + 1;
      size_t next = *span_cap ? *span_cap : 16;
      while (next < needed) {
        if (next > SIZE_MAX / 2) {
          next = needed;
          break;
        }
        next *= 2;
      }
      if (next > SIZE_MAX / sizeof(SourceSpan))
        return -1;
      SourceSpan *grown = realloc(*spans, next * sizeof(SourceSpan));
      if (!grown)
        return -1;
      *spans = grown;
      *span_cap = next;
    }
    (*spans)[*span_count].logical = *out;
    (*spans)[*span_count].phys_start = phys_start;
    (*spans)[*span_count].phys_end = phys_end;
    (*span_count) += 1;
  }

  buf[*out] = c;
  (*out) += 1;
  return 0;
}

int source_translate(Source *source) {
  if (!source || !source->contents)
    return -1;
  if (source->logical)
    return 0; /* already translated */

  size_t n = source->size;

  /* a file that needs no edits borrows the raw contents as the logical
     sequence: no CR, no trigraph starter, no splice starter, ends in LF */
  if (n > 0 && source->contents[n - 1] == '\n' &&
      !memchr(source->contents, '\r', n) &&
      !memchr(source->contents, '?', n) &&
      !memchr(source->contents, '\\', n)) {
    source->logical = source->contents;
    source->logical_borrowed = true;
    source->logical_size = n;
    return source_index_lines(source);
  }

  char *buf = malloc(n + 2);
  if (!buf)
    return -1;

  SourceSpan *spans = NULL;
  size_t span_count = 0;
  size_t span_cap = 0;
  int edited = 0;

  /* one character of lookahead: a splice deletes the backslash and the
     newline together, so each character waits for the next one */
  int held = 0;
  char held_char = 0;
  size_t held_start = 0;
  size_t held_end = 0;
  size_t out = 0;

  for (size_t i = 0; i < n;) {
    char c = source->contents[i];
    size_t start = i;
    size_t end = i + 1;
    size_t advance = 1;

    /* phase 1: trigraph replacement, greedy and left to right */
    if (c == '?' && i + 2 < n && source->contents[i + 1] == '?') {
      char replaced = source_trigraph(source->contents[i + 2]);
      if (replaced) {
        c = replaced;
        end = i + 3;
        advance = 3;
        edited = 1;
      }
    } else if (c == '\r') {
      /* phase 1: line ending normalization, CRLF and lone CR become LF */
      size_t width = (i + 1 < n && source->contents[i + 1] == '\n') ? 2 : 1;
      c = '\n';
      end = i + width;
      advance = width;
      edited = 1;
    }

    i += advance;

    /* phase 2: delete every backslash-newline splice, once, left to
       right; the held backslash (literal or from the ??/ trigraph)
       pairs with a following newline (including one from CRLF) */
    if (held && held_char == '\\' && c == '\n') {
      held = 0;
      edited = 1;
      continue;
    }
    if (held) {
      if (source_emit(&spans, &span_count, &span_cap, buf, &out, held_char,
                      held_start, held_end) != 0)
        goto fail;
    }
    held = 1;
    held_char = c;
    held_start = start;
    held_end = end;
  }

  if (held) {
    if (source_emit(&spans, &span_count, &span_cap, buf, &out, held_char,
                    held_start, held_end) != 0)
      goto fail;
  }

  /* a non-empty source file ends in a new-line character (C99 5.1.1.2) */
  if (out == 0 || buf[out - 1] != '\n') {
    if (source_emit(&spans, &span_count, &span_cap, buf, &out, '\n', n, n) != 0)
      goto fail;
  }

  buf[out] = '\0';

  /* nothing changed and nothing was appended: borrow the contents */
  if (!edited && out == n && n > 0 && source->contents[n - 1] == '\n') {
    free(buf);
    source->logical = source->contents;
    source->logical_borrowed = true;
  } else {
    source->logical = buf;
    source->logical_borrowed = false;
  }
  source->logical_size = out;

  if (span_count == 0) {
    free(spans);
    spans = NULL;
  } else if (span_count < span_cap) {
    SourceSpan *shrunk = realloc(spans, span_count * sizeof(SourceSpan));
    if (shrunk)
      spans = shrunk;
  }
  source->spans = spans;
  source->span_count = span_count;

  return source_index_lines(source);

fail:
  free(buf);
  free(spans);
  return -1;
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

/* last checkpoint anchored at or before `logical`, or NULL */
static const SourceSpan *source_span_for(const Source *source,
                                         size_t logical) {
  size_t low = 0;
  size_t high = source->span_count;
  while (low < high) {
    size_t mid = low + (high - low) / 2;
    if (source->spans[mid].logical <= logical)
      low = mid + 1;
    else
      high = mid;
  }
  return low ? &source->spans[low - 1] : NULL;
}

size_t source_phys_start(Source *source, size_t logical) {
  if (!source)
    return 0;
  if (logical >= source->logical_size)
    return source->size;
  const SourceSpan *span = source_span_for(source, logical);
  if (!span)
    return logical;
  if (span->logical == logical)
    return span->phys_start;
  return span->phys_end + (logical - span->logical - 1);
}

size_t source_phys_end(Source *source, size_t logical) {
  if (!source)
    return 0;
  if (logical >= source->logical_size)
    return source->size;
  const SourceSpan *span = source_span_for(source, logical);
  if (!span)
    return logical + 1;
  if (span->logical == logical)
    return span->phys_end;
  return span->phys_end + (logical - span->logical);
}
