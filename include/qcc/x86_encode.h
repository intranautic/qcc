#ifndef QCC_X86_ENCODE_H_
#define QCC_X86_ENCODE_H_

#include "qcc/x86.h"

/*
 * Encoder entry points for instructions the shared X86Opcode enum does not
 * cover.  Semantics match x86_emit(): return 0 on success, -1 on error; on
 * error no bytes are appended, the encoder becomes failed and the message is
 * available from x86_encoder_error().
 */

/*
 * Encode the one-operand INC/DEC forms (group 4/5): [66][REX] FE/FF with the
 * ModRM reg field carrying 0 for INC and 1 for DEC (nonzero dec selects DEC).
 * dst must be a GPR or memory operand with a valid width, as for NEG/NOT.
 */
int x86_emit_inc_dec(X86Encoder *enc, X86Op dst, int dec);

/* Encode the operand-less NOP (0x90). */
int x86_emit_nop(X86Encoder *enc);

/* Encode the operand-less LEAVE (0xC9). */
int x86_emit_leave(X86Encoder *enc);

#endif /* QCC_X86_ENCODE_H_ */
