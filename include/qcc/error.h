#ifndef ERROR_H_
#define ERROR_H_

#include <stdbool.h>

#include "qcc/source.h"
#include "qcc/token.h"

/*
 * Shared located-diagnostic helpers.
 *
 * Every helper writes a first line of the form
 *
 *     path:line:column: error: message
 *
 * to stderr, matching `source_error`, and returns 1 so that a caller can
 * propagate a positive status with `return qcc_error_...(...)`.  When
 * rendering is enabled, source line and caret context follow that line.
 * Note helpers use the same location rules and print `path:line:column:
 * note: message` without context.
 *
 * Positions are 1-based.  `qcc_error_token` uses the logical line and column
 * recorded on a preprocessing token, so a diagnostic reported after macro
 * expansion or a `#line` directive still points at its use site.  Rendering
 * maps the logical line back to the physical source line.
 */

/* located diagnostic with an explicit path */
int qcc_error_at(const char* path, int line, int column, const char* fmt, ...);

/* located diagnostic using the path of `source` */
int qcc_error_source(Source* source, int line, int column,
                     const char* fmt, ...);

/* located diagnostic at `token`; falls back to 1:1 when `token` is NULL */
int qcc_error_token(Source* source, const Token* token, const char* fmt, ...);

/* position just past the last character of `source` (end of file) */
void qcc_error_eof_position(Source* source, int* line, int* column);

/* located diagnostic at the end-of-file position of `source` */
int qcc_error_eof(Source* source, const char* fmt, ...);

/*
 * Located notes.  A note uses the same path and logical-position rules as
 * the error helpers, but prints `note:` instead of `error:` and carries no
 * source context.  Notes never change an exit status.
 */
int qcc_error_note_at(const char* path, int line, int column,
                      const char* fmt, ...);
int qcc_error_note_source(Source* source, int line, int column,
                          const char* fmt, ...);
int qcc_error_note_token(Source* source, const Token* token,
                         const char* fmt, ...);

/*
 * Opt-in source-context rendering.  When enabled, a diagnostic's first
 * line is unchanged and is followed by the offending source line and a
 * caret under the reported column (underlined over the token's span when
 * a length is known).  Rendering never changes the diagnostic itself, and
 * a position that cannot be rendered degrades to the unchanged single
 * line.
 */
/* diagnostic rendering: source line, caret and optional color */
void qcc_error_render(bool enable);

/* whether source-context rendering is enabled (off by default) */
bool qcc_error_render_enabled(void);

/* how source-context rendering uses color (auto is the default) */
typedef enum qcc_error_color {
  QCC_ERROR_COLOR_AUTO = 0, /* terminal detection, NO_COLOR and TERM=dumb */
  QCC_ERROR_COLOR_ALWAYS,   /* color whenever rendering is enabled */
  QCC_ERROR_COLOR_NEVER     /* never emit color escapes */
} QccErrorColor;

void qcc_error_set_color_mode(QccErrorColor mode);
QccErrorColor qcc_error_color_mode(void);
#endif // ERROR_H_
