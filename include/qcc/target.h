#ifndef TARGET_H_
#define TARGET_H_

#include <stdbool.h>

/*
 * Documented target profile.
 *
 * Every size, alignment, conversion rank, signedness and byte order the
 * frontend uses comes from one Target record.  Nothing in the frontend may
 * derive a type property from the host compiler: `sizeof` on a host type, a
 * host <limits.h> macro or a host endianness test is a bug.
 *
 * The numbers below are *target choices* of the profile documented in
 * docs/target.md, not C99 mandates.  C99 only constrains the relations
 * between the types (6.2.5p2) and leaves the concrete values to the
 * implementation.
 */

typedef enum {
  TARGET_TYPE_VOID = 0,
  TARGET_TYPE_BOOL,
  TARGET_TYPE_CHAR, /* plain char: signedness is a target choice */
  TARGET_TYPE_SCHAR,
  TARGET_TYPE_UCHAR,
  TARGET_TYPE_SHORT,
  TARGET_TYPE_USHORT,
  TARGET_TYPE_INT,
  TARGET_TYPE_UINT,
  TARGET_TYPE_LONG,
  TARGET_TYPE_ULONG,
  TARGET_TYPE_LLONG,
  TARGET_TYPE_ULLONG,
  TARGET_TYPE_FLOAT,
  TARGET_TYPE_DOUBLE,
  TARGET_TYPE_LDOUBLE,
  TARGET_TYPE_POINTER,
  TARGET_TYPE_ENUM, /* integer type an enumerated type is compatible
                       with (6.7.2.2p4) */
  TARGET_TYPE_COUNT
} TargetTypeId;

typedef struct target_type_info TargetTypeInfo;
struct target_type_info {
  TargetTypeId id;
  const char *name;
  int size;  /* bytes */
  int align; /* bytes */
  int rank;  /* integer conversion rank (6.3.1.1), 0 when
                the type is not an integer type */
  bool is_signed;
  bool is_integer;
  bool is_floating;
  const char *format;           /* floating representation, NULL otherwise */
  long long min_value;          /* smallest representable value */
  unsigned long long max_value; /* largest representable value */
};

typedef struct target Target;
struct target {
  const char *name;
  const char *triple;
  int byte_bits;       /* bits in a byte (6.2.5p3) */
  bool char_is_signed; /* plain char signedness (6.2.5p3) */
  bool little_endian;
  int va_list_size;  /* __builtin_va_list cell, owned by the backend ABI */
  int va_list_align;
  TargetTypeInfo types[TARGET_TYPE_COUNT];
};

/*
 * x86-64 Linux, LP64 (default).  The records are static and live for the
 * whole program.
 */
const Target *target_x86_64_linux(void);

/* x86-64 Windows, LLP64 (--target=amd64_win) */
const Target *target_x86_64_windows(void);

/* type record for `id`, NULL for a NULL target or an out of range id */
const TargetTypeInfo *target_type_info(const Target *target, TargetTypeId id);

#endif /* TARGET_H_ */
