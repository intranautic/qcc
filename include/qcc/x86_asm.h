#ifndef QCC_X86_ASM_H_
#define QCC_X86_ASM_H_

#include <stdint.h>

#include "qcc/llir.h"
#include "qcc/x86_object.h"

/*
 * Assemble the frontend-generated AT&T-syntax inline-assembly helper bodies
 * in module->asm_first and append them to obj's .text section.
 *
 * Each helper is emitted as a local STT_FUNC symbol (or global when the body
 * contains a matching .globl/.global directive). Internal labels and branches
 * are resolved locally; references to external symbols become undefined
 * symbols with PC32/ABS64 relocations; references to another helper symbol
 * become relocations against that helper's defined symbol; references to a
 * symbol already defined in obj (for example code or data emitted by the
 * generator before this call) become relocations against that existing
 * symbol. A helper whose name is already a defined symbol in obj is an error.
 *
 * Memory address registers may be 32-bit or 64-bit GPRs.  The encoder has no
 * address-size prefix, so a 32-bit base or index is encoded as its 64-bit
 * counterpart; this is semantics-preserving under the zero-extension
 * discipline of the generated code (a 32-bit register write zeroes bits
 * 32-63), which the leal 1(%edx), %eax idiom relies on.
 *
 * Both entry points validate all helper bodies before mutating obj.  parse and
 * encoding failures are reported through *error (set to a static diagnostic
 * buffer) and return -1; on success they return 0 and set *error to NULL.
 *
 * x86_assemble_helpers() assumes obj's .text section is empty and starts
 * helper placement at offset 0.  x86_assemble_helpers_at() accepts the current
 * .text size in text_offset (required because X86Object has no section-size
 * query API); it appends helper code after that offset and, when out_text_size
 * is non-NULL, returns the resulting .text size.  Callers appending helpers
 * after existing code must pass the exact current .text size.
 */
int x86_assemble_helpers(X86Object *obj, const IrModule *module,
                         const char **error);
int x86_assemble_helpers_at(X86Object *obj, const IrModule *module,
                            uint64_t text_offset, uint64_t *out_text_size,
                            const char **error);

#endif /* QCC_X86_ASM_H_ */
