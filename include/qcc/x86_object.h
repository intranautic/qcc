#ifndef QCC_X86_OBJECT_H_
#define QCC_X86_OBJECT_H_

#include <stddef.h>
#include <stdint.h>

typedef struct X86Object X86Object;

typedef enum {
  X86_OBJECT_ELF64 = 0,
  X86_OBJECT_COFF64 = 1
} X86ObjectFormat;

typedef enum {
  X86_SECTION_TEXT = 0,
  X86_SECTION_RODATA = 1,
  X86_SECTION_DATA = 2,
  X86_SECTION_BSS = 3,
  X86_SECTION_TDATA = 4,
  X86_SECTION_TBSS = 5,
  X86_SECTION_COUNT = 6
} X86Section;

enum {
  X86_SECTION_FLAG_ALLOC = 1u << 0,
  X86_SECTION_FLAG_WRITE = 1u << 1,
  X86_SECTION_FLAG_EXEC = 1u << 2,
  X86_SECTION_FLAG_CODE = 1u << 3,
  X86_SECTION_FLAG_TLS = 1u << 4
};
typedef uint32_t X86SectionFlags;

typedef enum {
  X86_SYMBOL_LOCAL = 0,
  X86_SYMBOL_GLOBAL = 1
} X86SymbolBinding;

typedef enum {
  X86_SYMBOL_DATA = 0,
  X86_SYMBOL_FUNCTION = 1,
  X86_SYMBOL_TLS = 2
} X86SymbolKind;

typedef uint32_t X86SymbolId;
#define X86_SYMBOL_NONE UINT32_MAX

typedef enum {
  X86_RELOC_ABS64 = 0,
  X86_RELOC_PC32 = 1,
  X86_RELOC_PLT32 = 2,
  X86_RELOC_TPOFF32 = 3
} X86RelocKind;

/*
 * Native x86-64 relocatable object writer for ELF64 and COFF64.
 *
 * Every fallible operation returns 0 on success and -1 on failure. The first
 * failure is recorded in the object and is sticky: the diagnostic is available
 * from x86_object_error() and further mutating calls and writes fail without
 * touching the recorded message. Invalid input is never written to disk.
 *
 * Section names are fixed: .text, .rodata, .data, .bss, .tdata, .tbss.
 * Default flags are ALLOC|EXEC|CODE, ALLOC, ALLOC|WRITE, ALLOC|WRITE,
 * ALLOC|WRITE|TLS, and ALLOC|WRITE|TLS respectively. Default alignment is 1.
 * x86_object_section_align() pads the current section end with zero bytes up
 * to the requested alignment and raises the section alignment to at least that
 * value; alignment must be a power of two in [1, 8192].
 *
 * Reserved bytes and alignment padding are zero. Appending to .bss or .tbss is
 * allowed only when every appended byte is zero; those sections occupy no file
 * bytes. TLS sections and symbols are ELF-only; COFF rejects them.
 *
 * x86_object_new() returns NULL for an unsupported format or allocation
 * failure. x86_object_error(NULL) returns a static diagnostic string.
 */
X86Object *x86_object_new(X86ObjectFormat format);
void x86_object_free(X86Object *obj);
const char *x86_object_error(const X86Object *obj);

int x86_object_section_append(X86Object *obj, X86Section section,
                              const void *data, size_t size);
int x86_object_section_reserve(X86Object *obj, X86Section section, uint64_t size);
int x86_object_section_align(X86Object *obj, X86Section section,
                             uint64_t alignment);
int x86_object_section_set_flags(X86Object *obj, X86Section section,
                                 X86SectionFlags flags);
/*
 * Returns the current logical section size, including reserved NOBITS bytes
 * and alignment padding. Returns 0 and stores the size in *out_size for valid
 * arguments, or -1 without touching *out_size for a null object, null output
 * or invalid section. The query is read-only: it never changes object state
 * or the sticky diagnostic and remains valid after a failed operation.
 */
int x86_object_section_size(const X86Object *obj, X86Section section,
                            uint64_t *out_size);

/*
 * Names are copied and may be any non-empty length. Defined symbols must lie
 * within their section when x86_object_write() runs; offset+size may not
 * overflow. Undefined symbols are always global external references with
 * ELF type STT_NOTYPE and COFF type 0. out_id may be NULL.
 */
int x86_object_add_symbol(X86Object *obj, const char *name,
                          X86Section section, uint64_t offset, uint64_t size,
                          X86SymbolKind kind, X86SymbolBinding binding,
                          X86SymbolId *out_id);
int x86_object_add_undefined(X86Object *obj, const char *name,
                             X86SymbolId *out_id);
/* Adds an undefined global ELF STT_TLS symbol; rejected for COFF. */
int x86_object_add_undefined_tls(X86Object *obj, const char *name,
                                 X86SymbolId *out_id);

/*
 * Finds a defined symbol by exact name. Returns 0 and stores its id when
 * found, 1 when no defined symbol has that name, and -1 on invalid arguments.
 */
int x86_object_find_symbol(const X86Object *obj, const char *name,
                           X86SymbolId *out_id);

/*
 * A relocation occupies an existing 8-byte (ABS64) or 4-byte (PC32/PLT32/
 * TPOFF32) field at section+offset. The writer owns those field bytes: ELF
 * zero-fills them and stores addend explicitly in .rela.*; COFF stores the
 * addend in the field. For ELF the relocation results are S+A, S+A-P, L+A-P
 * (PLT32), and S+A-TLS_TP (TPOFF32) where P is the field address. For COFF
 * ABS64 the result is S+A and the field holds A; PC32 computes
 * S+field-(P+4), so the field holds A+4 (a call whose target is the next
 * instruction uses A = -4 and therefore field 0). COFF rejects PLT32 and
 * TPOFF32, section relocations targeting TLS sections, and PC32 addends
 * outside [INT32_MIN-4, INT32_MAX-4].
 * Overlapping relocation fields and relocations in .bss or .tbss are rejected.
 */
int x86_object_add_reloc(X86Object *obj, X86Section section, uint64_t offset,
                         X86RelocKind kind, X86SymbolId target, int64_t addend);
/* Like x86_object_add_reloc() with S equal to the target section's base. */
int x86_object_add_section_reloc(X86Object *obj, X86Section section,
                                 uint64_t offset, X86RelocKind kind,
                                 X86Section target_section, int64_t addend);

/*
 * Validates the object, builds the complete file in memory, and writes it to
 * path. Output is deterministic (zero COFF timestamps, insertion-ordered
 * tables). COFF has no per-symbol size field; symbol sizes are still validated
 * against section bounds. COFF also limits section sizes, values, table
 * offsets, and total file size to 32 bits and relocation counts per section to
 * 16 bits; exceeding a format limit is an error. A failed write returns -1
 * with a diagnostic and makes no attempt to preserve a pre-existing file at
 * path.
 */
int x86_object_write(X86Object *obj, const char *path);

#endif /* QCC_X86_OBJECT_H_ */
