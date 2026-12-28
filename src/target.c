#include "qcc/target.h"
#include <stddef.h>

/*
 * x86-64 Linux, LP64.
 *
 * The values are written out as literals on purpose: the frontend must not
 * learn a type property from the host compiler that builds it.  They are
 * documented in docs/target.md.
 */
static const Target x86_64_linux = {
    .name = "x86-64 Linux (LP64)",
    .triple = "x86_64-unknown-linux-gnu",
    .byte_bits = 8,
    .char_is_signed = true,
    .little_endian = true,
    .va_list_size = 24,
    .va_list_align = 8,
    .types = {
        [TARGET_TYPE_VOID] = {TARGET_TYPE_VOID, "void", 0, 1, 0, false, false,
                              false, NULL, 0LL, 0ULL},
        [TARGET_TYPE_BOOL] = {TARGET_TYPE_BOOL, "_Bool", 1, 1, 1, false, true,
                              false, NULL, 0LL, 1ULL},
        [TARGET_TYPE_CHAR] = {TARGET_TYPE_CHAR, "char", 1, 1, 2, true, true,
                              false, NULL, -128LL, 127ULL},
        [TARGET_TYPE_SCHAR] = {TARGET_TYPE_SCHAR, "signed char", 1, 1,
                               2, true, true, false, NULL, -128LL, 127ULL},
        [TARGET_TYPE_UCHAR] = {TARGET_TYPE_UCHAR, "unsigned char", 1, 1, 2,
                               false, true, false, NULL, 0LL, 255ULL},
        [TARGET_TYPE_SHORT] = {TARGET_TYPE_SHORT, "short", 2, 2, 3, true, true,
                               false, NULL, -32768LL, 32767ULL},
        [TARGET_TYPE_USHORT] = {TARGET_TYPE_USHORT, "unsigned short", 2, 2, 3,
                                false, true, false, NULL, 0LL, 65535ULL},
        [TARGET_TYPE_INT] = {TARGET_TYPE_INT, "int", 4, 4, 4, true, true, false,
                             NULL, -2147483647LL - 1, 2147483647ULL},
        [TARGET_TYPE_UINT] = {TARGET_TYPE_UINT, "unsigned int", 4, 4, 4, false,
                              true, false, NULL, 0LL, 4294967295ULL},
        [TARGET_TYPE_LONG] = {TARGET_TYPE_LONG, "long", 8, 8, 5, true, true,
                              false, NULL, -9223372036854775807LL - 1,
                              9223372036854775807ULL},
        [TARGET_TYPE_ULONG] = {TARGET_TYPE_ULONG, "unsigned long", 8, 8, 5,
                               false, true, false, NULL, 0LL,
                               18446744073709551615ULL},
        [TARGET_TYPE_LLONG] = {TARGET_TYPE_LLONG, "long long", 8, 8, 6, true,
                               true, false, NULL, -9223372036854775807LL - 1,
                               9223372036854775807ULL},
        [TARGET_TYPE_ULLONG] = {TARGET_TYPE_ULLONG, "unsigned long long", 8, 8,
                                6, false, true, false, NULL, 0LL,
                                18446744073709551615ULL},
        [TARGET_TYPE_FLOAT] = {TARGET_TYPE_FLOAT, "float", 4, 4, 0, true, false,
                               true, "binary32", 0LL, 0ULL},
        [TARGET_TYPE_DOUBLE] = {TARGET_TYPE_DOUBLE, "double", 8, 8, 0, true,
                                false, true, "binary64", 0LL, 0ULL},
        [TARGET_TYPE_LDOUBLE] = {TARGET_TYPE_LDOUBLE, "long double", 16, 16, 0,
                                 true, false, true,
                                 "x87 extended (80-bit value in 16 bytes)", 0LL,
                                 0ULL},
        [TARGET_TYPE_POINTER] = {TARGET_TYPE_POINTER, "pointer", 8, 8, 0, false,
                                 false, false, NULL, 0LL, 0ULL},
        [TARGET_TYPE_ENUM] = {TARGET_TYPE_ENUM, "enum", 4, 4, 4, true, true,
                              false, NULL, -2147483647LL - 1, 2147483647ULL}}};

const Target *target_x86_64_linux(void) { return &x86_64_linux; }

/*
 * x86-64 Windows, LLP64: identical to Linux except long/unsigned long are
 * 32-bit and va_list is a single pointer-sized cell (the QBE amd64_win
 * backend owns the register save area layout).
 */
static const Target x86_64_windows = {
    .name = "x86-64 Windows (LLP64)",
    .triple = "x86_64-w64-mingw32",
    .byte_bits = 8,
    .char_is_signed = true,
    .little_endian = true,
    .va_list_size = 8,
    .va_list_align = 8,
    .types = {
        [TARGET_TYPE_VOID] = {TARGET_TYPE_VOID, "void", 0, 1, 0, false, false,
                              false, NULL, 0LL, 0ULL},
        [TARGET_TYPE_BOOL] = {TARGET_TYPE_BOOL, "_Bool", 1, 1, 1, false, true,
                              false, NULL, 0LL, 1ULL},
        [TARGET_TYPE_CHAR] = {TARGET_TYPE_CHAR, "char", 1, 1, 2, true, true,
                              false, NULL, -128LL, 127ULL},
        [TARGET_TYPE_SCHAR] = {TARGET_TYPE_SCHAR, "signed char", 1, 1,
                               2, true, true, false, NULL, -128LL, 127ULL},
        [TARGET_TYPE_UCHAR] = {TARGET_TYPE_UCHAR, "unsigned char", 1, 1, 2,
                               false, true, false, NULL, 0LL, 255ULL},
        [TARGET_TYPE_SHORT] = {TARGET_TYPE_SHORT, "short", 2, 2, 3, true, true,
                               false, NULL, -32768LL, 32767ULL},
        [TARGET_TYPE_USHORT] = {TARGET_TYPE_USHORT, "unsigned short", 2, 2, 3,
                                false, true, false, NULL, 0LL, 65535ULL},
        [TARGET_TYPE_INT] = {TARGET_TYPE_INT, "int", 4, 4, 4, true, true, false,
                             NULL, -2147483647LL - 1, 2147483647ULL},
        [TARGET_TYPE_UINT] = {TARGET_TYPE_UINT, "unsigned int", 4, 4, 4, false,
                              true, false, NULL, 0LL, 4294967295ULL},
        [TARGET_TYPE_LONG] = {TARGET_TYPE_LONG, "long", 4, 4, 5, true, true,
                              false, NULL, -2147483647LL - 1, 2147483647ULL},
        [TARGET_TYPE_ULONG] = {TARGET_TYPE_ULONG, "unsigned long", 4, 4, 5,
                               false, true, false, NULL, 0LL, 4294967295ULL},
        [TARGET_TYPE_LLONG] = {TARGET_TYPE_LLONG, "long long", 8, 8, 6, true,
                               true, false, NULL, -9223372036854775807LL - 1,
                               9223372036854775807ULL},
        [TARGET_TYPE_ULLONG] = {TARGET_TYPE_ULLONG, "unsigned long long", 8, 8,
                                6, false, true, false, NULL, 0LL,
                                18446744073709551615ULL},
        [TARGET_TYPE_FLOAT] = {TARGET_TYPE_FLOAT, "float", 4, 4, 0, true, false,
                               true, "binary32", 0LL, 0ULL},
        [TARGET_TYPE_DOUBLE] = {TARGET_TYPE_DOUBLE, "double", 8, 8, 0, true,
                                false, true, "binary64", 0LL, 0ULL},
        [TARGET_TYPE_LDOUBLE] = {TARGET_TYPE_LDOUBLE, "long double", 16, 16, 0,
                                 true, false, true,
                                 "x87 extended (80-bit value in 16 bytes)", 0LL,
                                 0ULL},
        [TARGET_TYPE_POINTER] = {TARGET_TYPE_POINTER, "pointer", 8, 8, 0, false,
                                 false, false, NULL, 0LL, 0ULL},
        [TARGET_TYPE_ENUM] = {TARGET_TYPE_ENUM, "enum", 4, 4, 4, true, true,
                              false, NULL, -2147483647LL - 1, 2147483647ULL}}};

const Target *target_x86_64_windows(void) { return &x86_64_windows; }

const TargetTypeInfo *target_type_info(const Target *target, TargetTypeId id) {
  if (!target || id < TARGET_TYPE_VOID || id >= TARGET_TYPE_COUNT)
    return NULL;
  return &target->types[id];
}
