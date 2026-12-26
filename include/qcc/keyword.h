#ifndef KEYWORD_H_
#define KEYWORD_H_

#include <stddef.h>

/* C99 keyword spellings (plus __thread); `sizeof` is included because the
 * parser dispatches on it through Token.is_keyword. Only the names are
 * stored: nothing dispatches on a keyword kind. The array is sized because
 * qcc rejects an unsized extern array against its definition. */
#define KWRD_COUNT 40
extern const char *kwrd_names[KWRD_COUNT];
extern const size_t kwrd_count;

#endif // KEYWORD_H_
