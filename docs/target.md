# Target profile: x86-64 Linux (LP64)

`qcc` checks declarations and expressions against one documented target
profile. The default profile is `target_x86_64_linux()` in `src/target.c`
(`--target=amd64_win` selects `target_x86_64_windows()`); whichever is
selected, it is the single source of every type property the frontend uses.

Nothing in the frontend may derive a type property from the compiler that
builds `qcc`: no `sizeof` on a host type, no host `<limits.h>` macro, no host
endianness test. Sizes, alignments, conversion ranks, signedness, value ranges
and byte order all come from the target record.

## These are target choices, not C99 mandates

C99 constrains the *relations* between the types (6.2.5p2: `char` is at least
as wide as... `int` is at least 16 bits, `long` at least 32, and so on) and
leaves the concrete numbers to the implementation. Everything in the table
below is therefore a property of this profile, and a different profile could
change any of it without violating C99.

## Global properties

| Property | Value |
| --- | --- |
| Triple | `x86_64-unknown-linux-gnu` |
| Data model | LP64 |
| Bits in a byte | 8 |
| Plain `char` is signed | yes |
| Byte order | little endian |

## Type properties

Sizes and alignments are in bytes.

| Type | Size | Align | Rank | Signed | Range |
| --- | --- | --- | --- | --- | --- |
| `void` | 0 (incomplete) | 1 | – | – | – |
| `_Bool` | 1 | 1 | 1 | no | 0 .. 1 |
| `char` | 1 | 1 | 2 | yes (target choice) | -128 .. 127 |
| `signed char` | 1 | 1 | 2 | yes | -128 .. 127 |
| `unsigned char` | 1 | 1 | 2 | no | 0 .. 255 |
| `short` | 2 | 2 | 3 | yes | -32768 .. 32767 |
| `unsigned short` | 2 | 2 | 3 | no | 0 .. 65535 |
| `int` | 4 | 4 | 4 | yes | -2147483648 .. 2147483647 |
| `unsigned int` | 4 | 4 | 4 | no | 0 .. 4294967295 |
| `long` | 8 | 8 | 5 | yes | -9223372036854775808 .. 9223372036854775807 |
| `unsigned long` | 8 | 8 | 5 | no | 0 .. 18446744073709551615 |
| `long long` | 8 | 8 | 6 | yes | -9223372036854775808 .. 9223372036854775807 |
| `unsigned long long` | 8 | 8 | 6 | no | 0 .. 18446744073709551615 |
| pointer | 8 | 8 | – | – | – |
| `enum` | 4 | 4 | 4 | yes | same as `int` |

Floating types:

| Type | Size | Align | Representation |
| --- | --- | --- | --- |
| `float` | 4 | 4 | binary32 |
| `double` | 8 | 8 | binary64 |
| `long double` | 16 | 16 | x87 extended (80-bit value stored in 16 bytes) |

## Integer conversion ranks

The rank column is the conversion rank of C99 6.3.1.1. Ranks are recorded
independently of width: they order the integer types for the usual arithmetic
conversions and are not derived from `size`. An unsigned type has the rank of
its signed counterpart, which is what makes `unsigned int` win over `int` in a
mixed conversion even though both are four bytes here.

`long` and `long long` have the same width on this profile but different
ranks, so the rank table, not the width, decides which type a mixed
expression has.

## How the profile is used

* `type_bind_target()` fills the canonical predicate types (`pred_int`,
  `pred_ldouble`, ...) from the record; the predicate types carry no literal
  size of their own.
* `type_ptrto()` takes the pointer size and alignment from the record.
* `type_rank()` and `type_conv()` implement the usual arithmetic conversions
  from the recorded ranks, widths and signedness.
* Integer constants are typed by walking the recorded ranges (6.4.4.1), not
  by asking the host what fits.
* `semantics_check()` records the resolved size, alignment, linkage and
  storage duration on the tree; the dump prints them.

## Windows profile (`--target=amd64_win`)

`target_x86_64_windows()` is the same x86-64 profile with the Windows LLP64
data model and the Windows `va_list` representation:

| Property | Linux (LP64) | Windows (LLP64) |
| --- | --- | --- |
| Triple | `x86_64-unknown-linux-gnu` | `x86_64-w64-mingw32` |
| `long` / `unsigned long` | 8 bytes | 4 bytes, 32-bit ranges |
| `va_list` | 24-byte struct (array of 1) | 8-byte pointer |

Everything else — `char` signedness, `long long`, pointer width, floating
types (including `long double`), ranks and byte order — is identical. The
`--target` value also selects the native backend target (`amd64_sysv` →
ELF64, `amd64_win` → COFF64). On a Windows host the default target is
`amd64_win`; linking a Windows target uses `clang` (or `clang-cl`) on Windows
hosts and `x86_64-w64-mingw32-gcc` on POSIX hosts.
