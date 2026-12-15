#ifndef QCC_CHARLIT_H_
#define QCC_CHARLIT_H_

#include <stdint.h>

/* Evaluate a C character constant spelling, including an optional L prefix.
 * Returns 0 on success and -1 when the spelling is malformed. */
int char_literal_eval(const char *spelling, int64_t *out);

#endif
