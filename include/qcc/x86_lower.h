#ifndef QCC_X86_LOWER_H_
#define QCC_X86_LOWER_H_

#include "qcc/llir.h"
#include "qcc/target.h"
#include "qcc/x86_object.h"

/*
 * Lower a complete LLIR module to a relocatable x86-64 native object.
 *
 * target must describe x86-64 Linux (ELF64 / System V AMD64) or x86-64
 * Windows (COFF64 / Microsoft x64).  Every IR temporary gets a fixed stack
 * slot; calls use the ABI argument/return registers and a small fixed scratch
 * register set (rax, rcx, rdx, r10, r11, xmm0, xmm1).
 *
 * On success returns a new X86Object owned by the caller (release with
 * x86_object_free()) and, when error is non-NULL, stores NULL in *error.
 *
 * On failure returns NULL and, when error is non-NULL, stores a diagnostic
 * string describing the unsupported construct or codegen failure.  The
 * diagnostic lives in static storage inside this translation unit and remains
 * valid until the next call to x86_lower_module().
 */
X86Object *x86_lower_module(const IrModule *module, const Target *target,
                            const char **error);

#endif /* QCC_X86_LOWER_H_ */
