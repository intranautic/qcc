#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "qcc/color.h"
#include "qcc/error.h"

/* the name diagnostics report for a Source: a #line rename (6.10.4p3)
   is the presumed file, otherwise the opening name is kept */
static const char* source_report_path(const Source* source) {
  if (!source)
    return "<unknown>";
  if (source->line_name)
    return source->line_name;
  return source->path ? source->path : "<unknown>";
}

#define QCC_ERROR_PATH(source) source_report_path(source)

/* opt-in source-context rendering, off by default */
static bool g_render = false;

/* auto: color only on a terminal; overrides let the driver select */
static QccErrorColor g_color_mode = QCC_ERROR_COLOR_AUTO;

void qcc_error_render(bool enable) {
  g_render = enable;
}

bool qcc_error_render_enabled(void) {
  return g_render;
}

void qcc_error_set_color_mode(QccErrorColor mode) {
  g_color_mode = mode;
}

QccErrorColor qcc_error_color_mode(void) {
  return g_color_mode;
}

/* tab stop width used when measuring and echoing source lines */
#define RENDER_TAB_WIDTH 8

/*
 * Color reaches only the caret line of the opt-in rendering.  In auto
 * mode it is limited to a terminal: NO_COLOR of any value disables it and
 * a dumb TERM has no escape sequences.  An unset TERM keeps color
 * available, like gcc.  Explicit always/never modes from the driver
 * override the environment and terminal detection.
 */
static bool render_color(void) {
  const char* term;

  if (!g_render || g_color_mode == QCC_ERROR_COLOR_NEVER)
    return false;
  if (g_color_mode == QCC_ERROR_COLOR_ALWAYS)
    return true;
  if (getenv("NO_COLOR"))
    return false;
  term = getenv("TERM");
  if (term && strcmp(term, "dumb") == 0)
    return false;
  return isatty(fileno(stderr)) != 0;
}

/*
 * Visual width of `count` bytes of `text`, whose first byte sits at visual
 * column `base` (0-based, from the line start).  A tab advances to the next
 * tab stop; every other byte, control characters included, counts as one.
 */
static int render_width(const char* text, int base, int count) {
  int width = 0;
  int i;

  for (i = 0; i < count; i++) {
    if (text[i] == '\t')
      width += RENDER_TAB_WIDTH - (base + width) % RENDER_TAB_WIDTH;
    else
      width++;
  }
  return width;
}

/*
 * Write `count` bytes of a source line to stderr, expanding tabs and
 * replacing control characters with '?' so the caret line stays aligned.
 */
static void render_line_bytes(const char* text, int count) {
  int column = 0;
  int i;

  for (i = 0; i < count; i++) {
    unsigned char c = (unsigned char)text[i];

    if (c == '\t') {
      int pad = RENDER_TAB_WIDTH - column % RENDER_TAB_WIDTH;
      int j;

      for (j = 0; j < pad; j++)
        fputc(' ', stderr);
      column += pad;
    } else {
      if (c < 0x20 || c == 0x7f)
        c = '?';
      fputc(c, stderr);
      column++;
    }
  }
}

/*
 * Locate the text of 1-based `line` in `contents`.  Returns the length of
 * the line excluding its terminator, or -1 when the line does not exist.
 */
static long render_find_line(const char* contents, size_t size, int line,
                             const char** text) {
  size_t offset = 0;
  long seen = 0;
  const char* newline;

  if (line < 1)
    return -1;
  while (offset < size && seen < line - 1) {
    if (contents[offset] == '\n')
      seen++;
    offset++;
  }
  if (seen < line - 1 || offset >= size)
    return -1;
  newline = memchr(contents + offset, '\n', size - offset);
  *text = contents + offset;
  if (newline)
    return (long)(newline - (contents + offset));
  return (long)(size - offset);
}

/*
 * Read a whole file for rendering when no in-memory text is available.
 * Returns malloc'd NUL-terminated contents and sets *size, or NULL.
 */
static char* render_read_file(const char* path, size_t* size) {
  FILE* file;
  struct stat info;
  long length;
  char* contents;

  *size = 0;
  file = fopen(path, "rb");
  if (!file)
    return NULL;
  if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode)) {
    fclose(file);
    return NULL;
  }
  if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
      length > INT_MAX - 1 || fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return NULL;
  }
  contents = malloc((size_t)length + 1);
  if (!contents) {
    fclose(file);
    return NULL;
  }
  if (length > 0 && fread(contents, (size_t)length, 1, file) != 1) {
    free(contents);
    fclose(file);
    return NULL;
  }
  contents[length] = '\0';
  fclose(file);
  *size = (size_t)length;
  return contents;
}

/*
 * Length of `token`'s physical span when it lies on `line`, else 0.  A
 * #line rename shifts the reported line but not the physical span; accept
 * the token only when its physical line maps back to the reported line.
 */
static int render_token_span(Source* source, const Token* token, int line) {
  int span_line = 1;
  int span_column = 1;
  long long expected;
  size_t span;

  if (!source || !token || token->origin != source || !source->contents)
    return 0;
  if (token->phys_end <= token->phys_start || token->phys_start >= source->size)
    return 0;
  source_position(source, token->phys_start, &span_line, &span_column);
  expected = (long long)span_line + source->line_delta;
  if (expected != (long long)line || span_column != token->column)
    return 0;
  span = token->phys_end - token->phys_start;
  if (token->phys_end > source->size)
    span = source->size - token->phys_start;
  return span > 0 ? (int)span : 0;
}

/*
 * Print the source line of the diagnostic followed by a caret under
 * `column`, underlined over `span` columns when a length is known.  Any
 * position that cannot be rendered degrades to printing nothing at all,
 * leaving the diagnostic's single line unchanged.
 */
static void render_context(Source* source, const char* path, int line,
                           int column, int span) {
  const char* line_text = NULL;
  char* heap = NULL;
  size_t size = 0;
  long length = -1;
  bool color;
  int physical_line = line;
  int pad;
  int width;
  int i;

  if (line < 1 || column < 1)
    return;
  if (source) {
    long long mapped = (long long)line - source->line_delta;
    if (mapped < 1 || mapped > INT_MAX)
      return; /* a #line directive mapped this outside the file */
    physical_line = (int)mapped;
    if (source->contents) {
      length = render_find_line(source->contents, source->size, physical_line,
                                &line_text);
    } else if (source->path) {
      heap = render_read_file(source->path, &size);
      if (heap)
        length = render_find_line(heap, size, physical_line, &line_text);
    }
  } else if (path && strcmp(path, "<unknown>") != 0) {
    heap = render_read_file(path, &size);
    if (heap)
      length = render_find_line(heap, size, line, &line_text);
  }
  if (length < 0 || length > (long)INT_MAX)
    goto done; /* no such line: degrade */
  if (length > 0 && line_text[length - 1] == '\r')
    length--; /* raw CRLF text is kept in contents */
  if ((long)column > length)
    goto done; /* column past the end of the line: degrade */

  render_line_bytes(line_text, (int)length);
  fputc('\n', stderr);

  if (span < 1)
    span = 1;
  if (span > (int)length - column + 1)
    span = (int)length - column + 1;
  pad = render_width(line_text, 0, column - 1);
  width = render_width(line_text + column - 1, pad, span);

  color = render_color();
  if (color)
    fputs(BRED, stderr);
  while (pad-- > 0)
    fputc(' ', stderr);
  fputc('^', stderr);
  for (i = 1; i < width; i++)
    fputc('~', stderr);
  if (color)
    fputs(COLOR_RESET, stderr);
  fputc('\n', stderr);

done:
  free(heap);
}

/* the single-diagnostic path: one header line, then optional rendering */
static int error_emit(Source* source, const char* path, int line, int column,
                      int span, const char* fmt, va_list args) {
  fprintf(stderr, "%s:%d:%d: error: ", path ? path : "<unknown>", line, column);
  vfprintf(stderr, fmt, args);
  fputc('\n', stderr);
  if (g_render)
    render_context(source, path, line, column, span);
  return 1;
}

int qcc_error_at(const char* path, int line, int column, const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = error_emit(NULL, path, line, column, 0, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_source(Source* source, int line, int column,
                     const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = error_emit(source, QCC_ERROR_PATH(source), line, column, 0, fmt,
                      args);
  va_end(args);
  return status;
}

/* map a physical source line through any active #line adjustment */
static int source_logical_line(const Source* source, int physical_line) {
  long long line = (long long)physical_line +
                   (source ? source->line_delta : 0);
  if (line < INT_MIN || line > INT_MAX)
    return physical_line;
  return (int)line;
}

/*
 * Legacy entry point used by the preprocessor, lexer and lowering.  Its
 * position is physical, so report it through any #line mapping before
 * sharing the central located-diagnostic path (and its rendering).
 */
int source_error(Source* source, int line, int column, const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = error_emit(source, QCC_ERROR_PATH(source),
                      source_logical_line(source, line), column, 0, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_token(Source* source, const Token* token, const char* fmt, ...) {
  va_list args;
  int status;
  int line = 1;
  int column = 1;
  int span = 0;

  if (token) {
    line = token->line;
    column = token->column;
    /* a token spliced from a header reports its own file (6.10.3.4) */
    if (token->origin)
      source = token->origin;
    span = render_token_span(source, token, line);
  }

  va_start(args, fmt);
  status = error_emit(source, QCC_ERROR_PATH(source), line, column, span, fmt,
                      args);
  va_end(args);
  return status;
}

void qcc_error_eof_position(Source* source, int* line, int* column) {
  int at_line = 1;
  int at_column = 1;

  if (source)
    source_position(source, source->size, &at_line, &at_column);

  if (line)
    *line = at_line;
  if (column)
    *column = at_column;
  return;
}

int qcc_error_eof(Source* source, const char* fmt, ...) {
  va_list args;
  int status;
  int line = 1;
  int column = 1;

  qcc_error_eof_position(source, &line, &column);
  line = source_logical_line(source, line);

  va_start(args, fmt);
  status = error_emit(source, QCC_ERROR_PATH(source), line, column, 0, fmt,
                      args);
  va_end(args);
  return status;
}

/* a note is one header line; it never consumes a failure status */
static int note_emit(const char* path, int line, int column,
                     const char* fmt, va_list args) {
  fprintf(stderr, "%s:%d:%d: note: ", path ? path : "<unknown>", line, column);
  vfprintf(stderr, fmt, args);
  fputc('\n', stderr);
  return 1;
}

int qcc_error_note_at(const char* path, int line, int column,
                      const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = note_emit(path, line, column, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_note_source(Source* source, int line, int column,
                          const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = note_emit(QCC_ERROR_PATH(source), line, column, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_note_token(Source* source, const Token* token,
                         const char* fmt, ...) {
  va_list args;
  int status;
  int line = 1;
  int column = 1;

  if (token) {
    line = token->line;
    column = token->column;
    if (token->origin)
      source = token->origin;
  }

  va_start(args, fmt);
  status = note_emit(QCC_ERROR_PATH(source), line, column, fmt, args);
  va_end(args);
  return status;
}
