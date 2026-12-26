#include "qcc/keyword.h"

const char *kwrd_names[KWRD_COUNT] = {
    "switch",    "case",      "default",  "if",        "else",
    "for",       "while",     "do",       "continue",  "goto",
    "break",     "return",    "typedef",  "extern",    "static",
    "auto",      "register",  "void",     "char",      "short",
    "int",       "long",      "float",    "double",    "signed",
    "unsigned",  "_Bool",     "_Complex", "_Imaginary", "const",
    "restrict",  "volatile",  "struct",   "union",     "enum",
    "inline",    "_Atomic",   "_Thread_local", "__thread", "sizeof",
};

/* KWRD_COUNT must match the initializer count above (a short list would
 * leave NULL entries for lexer_create to insert). */
typedef char kwrd_count_check[(sizeof(kwrd_names) / sizeof(kwrd_names[0]) ==
                               KWRD_COUNT)
                                  ? 1
                                  : -1];

const size_t kwrd_count = sizeof(kwrd_names) / sizeof(kwrd_names[0]);
