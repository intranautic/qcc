#ifndef PREPROCESS_H_
#define PREPROCESS_H_

#include "qcc/lexer.h"

int preprocess_directive(Lexer* lexer);

/*
 * Run C99 translation phase 4 over the preprocessing token scan currently
 * held by `lexer` (6.10, 6.10.3, 6.10.3.4-5, 6.10.7):
 *
 *   - a `#` is a directive only when it is the first token of a logical line;
 *   - `#define` of an object-like macro and `#undef` are supported, the null
 *     directive is ignored and every other directive is rejected;
 *   - a function-like macro definition is rejected;
 *   - macro names are replaced in text lines and the replacement list is
 *     rescanned with the names being replaced disabled, so a recursive
 *     reference terminates;
 *   - tokens are never joined.
 *
 * On success the expanded token sequence replaces the scan and 0 is returned.
 * Returns a positive status after a located diagnostic on stderr and -1 on a
 * programming error.
 */
int preprocess_run(Lexer* lexer);
#endif // PREPROCESS_H_
