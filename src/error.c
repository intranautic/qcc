#include <stdarg.h>
#include <stdio.h>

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

static int error_vprint(const char* path, int line, int column,
                        const char* fmt, va_list args) {
  fprintf(stderr, "%s:%d:%d: error: ", path ? path : "<unknown>", line, column);
  vfprintf(stderr, fmt, args);
  fputc('\n', stderr);
  return 1;
}

int qcc_error_at(const char* path, int line, int column, const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = error_vprint(path, line, column, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_source(Source* source, int line, int column,
                     const char* fmt, ...) {
  va_list args;
  int status;

  va_start(args, fmt);
  status = error_vprint(QCC_ERROR_PATH(source), line, column, fmt, args);
  va_end(args);
  return status;
}

int qcc_error_token(Source* source, const Token* token, const char* fmt, ...) {
  va_list args;
  int status;
  int line = 1;
  int column = 1;

  if (token) {
    line = token->line;
    column = token->column;
    /* a token spliced from a header reports its own file (6.10.3.4) */
    if (token->origin)
      source = token->origin;
  }

  va_start(args, fmt);
  status = error_vprint(QCC_ERROR_PATH(source), line, column, fmt, args);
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

  va_start(args, fmt);
  status = error_vprint(QCC_ERROR_PATH(source), line, column, fmt, args);
  va_end(args);
  return status;
}
