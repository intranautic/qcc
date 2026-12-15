#ifndef ERROR_H_
#define ERROR_H_

#include <stdbool.h>

#include "qcc/source.h"
#include "qcc/token.h"

/*
 * Shared located-diagnostic helpers.
 *
 * Every helper writes exactly one line of the form
 *
 *     path:line:column: error: message
 *
 * to stderr, matching `source_error`, and returns 1 so that a caller can
 * propagate a positive status with `return qcc_error_...(...)`.
 *
 * Positions are 1-based.  `qcc_error_token` uses the physical line and column
 * recorded on a preprocessing token, so a diagnostic reported after macro
 * expansion still points at the use site.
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
 * Opt-in source-context rendering.  When enabled, a diagnostic's first
 * line is unchanged and is followed by the offending source line and a
 * caret under the reported column (underlined over the token's span when
 * a length is known).  Rendering never changes the diagnostic itself, and
 * a position that cannot be rendered degrades to the unchanged single
 * line.
 */
void qcc_error_render(bool enable);

/* whether source-context rendering is enabled (off by default) */
bool qcc_error_render_enabled(void);
#endif // ERROR_H_
