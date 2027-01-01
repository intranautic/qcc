#ifndef PREPROCESS_INTERNAL_H_
#define PREPROCESS_INTERNAL_H_

#include "qcc/preprocess.h"

/*
 * Private preprocessing contracts shared between implementation files.
 */

/* Shared #line location adjustment (implemented in src/preprocess.c). */
void pp_apply_line_delta(PpTokenList *out, size_t first, int delta);

/* Include resolution and splicing (src/include.c). */
int include_process(Lexer *lexer, Source *includer, const Token *directive,
                    const char *filename, int angled);
int include_next_process(Lexer *lexer, Source *includer,
                         const Token *directive, const char *filename,
                         int angled);
int include_exists(Lexer *lexer, Source *includer, const char *filename,
                   int angled, int next);

/* Conditional-group state across included headers (src/directive.c). */
int conditional_balance(Source *source, size_t base);
size_t conditional_depth(void);

#endif
