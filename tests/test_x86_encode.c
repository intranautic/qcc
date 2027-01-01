#include "qcc/x86.h"
#include "qcc/x86_encode.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_bytes(const char *name, const uint8_t *got, size_t got_len,
                        const uint8_t *want, size_t want_len) {
  size_t i;
  if (got_len != want_len) {
    fprintf(stderr, "FAIL %s: length %zu, expected %zu\n", name, got_len,
            want_len);
    assert(0);
  }
  for (i = 0; i < want_len; i++) {
    if (got[i] != want[i]) {
      fprintf(stderr, "FAIL %s: byte %zu = 0x%02x, expected 0x%02x\n", name, i,
              (unsigned)got[i], (unsigned)want[i]);
      assert(0);
    }
  }
}

#define EXPECT_INST(name, inst_expr, ...)                                  \
  do {                                                                     \
    const uint8_t want_[] = {__VA_ARGS__};                                 \
    X86Inst inst_ = (inst_expr);                                           \
    X86Encoder *enc_ = x86_encoder_new();                                  \
    assert(enc_ != NULL);                                                  \
    if (x86_emit(enc_, &inst_) != 0) {                                     \
      fprintf(stderr, "FAIL %s: emit failed: %s\n", name,                  \
              x86_encoder_error(enc_));                                    \
      assert(0);                                                           \
    }                                                                      \
    if (x86_encoder_finish(enc_) != 0) {                                   \
      fprintf(stderr, "FAIL %s: finish failed: %s\n", name,                \
              x86_encoder_error(enc_));                                    \
      assert(0);                                                           \
    }                                                                      \
    if (x86_encoder_reloc_count(enc_) != 0) {                              \
      fprintf(stderr, "FAIL %s: unexpected relocation\n", name);           \
      assert(0);                                                           \
    }                                                                      \
    check_bytes(name, x86_encoder_code(enc_), x86_encoder_code_size(enc_), \
                want_, sizeof want_);                                      \
    x86_encoder_free(enc_);                                                \
  } while (0)

static void expect_fail(const char *name, X86Inst inst) {
  X86Encoder *enc = x86_encoder_new();
  X86Inst ok = x86_inst0(X86_CDQ);
  int r;
  assert(enc != NULL);
  r = x86_emit(enc, &inst);
  if (r == 0) {
    fprintf(stderr, "FAIL %s: expected emit failure\n", name);
    assert(0);
  }
  if (x86_encoder_error(enc) == NULL || x86_encoder_error(enc)[0] == '\0') {
    fprintf(stderr, "FAIL %s: error message is empty\n", name);
    assert(0);
  }
  if (x86_emit(enc, &ok) != -1) {
    fprintf(stderr, "FAIL %s: emit after failure must fail\n", name);
    assert(0);
  }
  if (x86_encoder_finish(enc) != -1) {
    fprintf(stderr, "FAIL %s: finish after failure must fail\n", name);
    assert(0);
  }
  x86_encoder_free(enc);
}

static void test_mov(void) {
  EXPECT_INST("mov rax, rbx", x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                                         x86_reg(X86_REG_RBX, X86_WIDTH_64)),
              0x48, 0x89, 0xD8);
  EXPECT_INST("mov r8, r9", x86_inst2(X86_MOV, x86_reg(X86_REG_R8, X86_WIDTH_64),
                                       x86_reg(X86_REG_R9, X86_WIDTH_64)),
              0x4D, 0x89, 0xC8);
  EXPECT_INST("mov rax, imm64",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(0x1122334455667788LL)),
              0x48, 0xB8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11);
  EXPECT_INST("mov r9, -1",
              x86_inst2(X86_MOV, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_imm(-1)),
              0x49, 0xB9, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("mov r10, uimm64 max",
              x86_inst2(X86_MOV, x86_reg(X86_REG_R10, X86_WIDTH_64),
                        x86_uimm(~0ULL)),
              0x49, 0xBA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("mov eax, imm32",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0x12345678)),
              0xB8, 0x78, 0x56, 0x34, 0x12);
  EXPECT_INST("mov eax, max u32",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0xFFFFFFFFULL)),
              0xB8, 0xFF, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("mov eax, min s32",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_imm(-2147483648LL)),
              0xB8, 0x00, 0x00, 0x00, 0x80);
  EXPECT_INST("mov r10d, 1", x86_inst2(X86_MOV, x86_reg(X86_REG_R10, X86_WIDTH_32),
                                         x86_imm(1)),
              0x41, 0xBA, 0x01, 0x00, 0x00, 0x00);
  EXPECT_INST("mov ax, 0x1234",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_16),
                        x86_uimm(0x1234)),
              0x66, 0xB8, 0x34, 0x12);
  EXPECT_INST("mov r8w, 0x1234",
              x86_inst2(X86_MOV, x86_reg(X86_REG_R8, X86_WIDTH_16),
                        x86_uimm(0x1234)),
              0x66, 0x41, 0xB8, 0x34, 0x12);
  EXPECT_INST("mov al, 5",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_8),
                        x86_uimm(5)),
              0xB0, 0x05);
  EXPECT_INST("mov spl, 5",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RSP, X86_WIDTH_8),
                        x86_uimm(5)),
              0x40, 0xB4, 0x05);
  EXPECT_INST("mov r8b, 5",
              x86_inst2(X86_MOV, x86_reg(X86_REG_R8, X86_WIDTH_8),
                        x86_uimm(5)),
              0x41, 0xB0, 0x05);
  EXPECT_INST("mov sil, dil",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RSI, X86_WIDTH_8),
                        x86_reg(X86_REG_RDI, X86_WIDTH_8)),
              0x40, 0x88, 0xFE);
  EXPECT_INST("mov rax, [rbx]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 0)),
              0x48, 0x8B, 0x03);
  EXPECT_INST("mov [rbx], rax",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 0),
                        x86_reg(X86_REG_RAX, X86_WIDTH_64)),
              0x48, 0x89, 0x03);
  EXPECT_INST("mov r8, [r9+16]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_R8, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R9, 16)),
              0x4D, 0x8B, 0x41, 0x10);
  EXPECT_INST("mov [r9+16], r8",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_R9, 16),
                        x86_reg(X86_REG_R8, X86_WIDTH_64)),
              0x4D, 0x89, 0x41, 0x10);
  EXPECT_INST("mov qword [rax], 1",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_imm(1)),
              0x48, 0xC7, 0x00, 0x01, 0x00, 0x00, 0x00);
  EXPECT_INST("mov qword [rax], -2",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_imm(-2)),
              0x48, 0xC7, 0x00, 0xFE, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("mov qword [rax], min s32",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_imm(-2147483648LL)),
              0x48, 0xC7, 0x00, 0x00, 0x00, 0x00, 0x80);
  EXPECT_INST("mov qword [rax], max s32",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_uimm(0x7FFFFFFFULL)),
              0x48, 0xC7, 0x00, 0xFF, 0xFF, 0xFF, 0x7F);
  EXPECT_INST("mov dword [rax], 0x89abcdef",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_32, X86_REG_RAX, 0),
                        x86_uimm(0x89ABCDEFULL)),
              0xC7, 0x00, 0xEF, 0xCD, 0xAB, 0x89);
  EXPECT_INST("mov word [rax], 0xbeef",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_16, X86_REG_RAX, 0),
                        x86_uimm(0xBEEF)),
              0x66, 0xC7, 0x00, 0xEF, 0xBE);
  EXPECT_INST("mov byte [rax], 0xff",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0),
                        x86_uimm(0xFF)),
              0xC6, 0x00, 0xFF);
  EXPECT_INST("mov byte [rsp], spl",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_8, X86_REG_RSP, 0),
                        x86_reg(X86_REG_RSP, X86_WIDTH_8)),
              0x40, 0x88, 0x24, 0x24);
  EXPECT_INST("mov al, [rbp]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_8),
                        x86_mem_base(X86_WIDTH_8, X86_REG_RBP, 0)),
              0x8A, 0x45, 0x00);
}

static void test_addressing(void) {
  EXPECT_INST("mov rax, [rsp]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RSP, 0)),
              0x48, 0x8B, 0x04, 0x24);
  EXPECT_INST("mov rax, [r12]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R12, 0)),
              0x49, 0x8B, 0x04, 0x24);
  EXPECT_INST("mov rax, [rbp]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 0)),
              0x48, 0x8B, 0x45, 0x00);
  EXPECT_INST("mov rax, [r13]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R13, 0)),
              0x49, 0x8B, 0x45, 0x00);
  EXPECT_INST("mov rax, [rbp+8]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 8)),
              0x48, 0x8B, 0x45, 0x08);
  EXPECT_INST("mov rax, [r13+8]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R13, 8)),
              0x49, 0x8B, 0x45, 0x08);
  EXPECT_INST("mov rax, [rbp-128]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, -128)),
              0x48, 0x8B, 0x45, 0x80);
  EXPECT_INST("mov rax, [rbp+127]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 127)),
              0x48, 0x8B, 0x45, 0x7F);
  EXPECT_INST("mov rax, [rbp+128]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 128)),
              0x48, 0x8B, 0x85, 0x80, 0x00, 0x00, 0x00);
  EXPECT_INST("mov rax, [rbp-129]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, -129)),
              0x48, 0x8B, 0x85, 0x7F, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("mov rax, [rax+rbx*4]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RAX, X86_REG_RBX, 4,
                                0)),
              0x48, 0x8B, 0x04, 0x98);
  EXPECT_INST("mov rax, [rsp+r12*4]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RSP, X86_REG_R12, 4,
                                0)),
              0x4A, 0x8B, 0x04, 0xA4);
  EXPECT_INST("mov rax, [r12+r13*8-16]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_R12, X86_REG_R13, 8,
                                -16)),
              0x4B, 0x8B, 0x44, 0xEC, 0xF0);
  EXPECT_INST("mov rax, [rbx*4+16]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_NONE, X86_REG_RBX, 4,
                                16)),
              0x48, 0x8B, 0x04, 0x9D, 0x10, 0x00, 0x00, 0x00);
  EXPECT_INST("mov rax, [0x12345678]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_NONE, X86_REG_NONE, 0,
                                0x12345678)),
              0x48, 0x8B, 0x04, 0x25, 0x78, 0x56, 0x34, 0x12);
  EXPECT_INST("mov rax, [rcx+rdx*8]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RCX, X86_REG_RDX, 8,
                                0)),
              0x48, 0x8B, 0x04, 0xD1);
  EXPECT_INST("mov rax, [r8+r11*2+0x1234]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_R8, X86_REG_R11, 2,
                                0x1234)),
              0x4B, 0x8B, 0x84, 0x58, 0x34, 0x12, 0x00, 0x00);
  EXPECT_INST("mov word [rsp], 1",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_16, X86_REG_RSP, 0),
                        x86_uimm(1)),
              0x66, 0xC7, 0x04, 0x24, 0x01, 0x00);
  EXPECT_INST("push qword [r13]",
              x86_inst1(X86_PUSH, x86_mem_base(X86_WIDTH_64, X86_REG_R13, 0)),
              0x41, 0xFF, 0x75, 0x00);
  EXPECT_INST("pop qword [r12+8]",
              x86_inst1(X86_POP, x86_mem_base(X86_WIDTH_64, X86_REG_R12, 8)),
              0x41, 0x8F, 0x44, 0x24, 0x08);
}

static void test_alu(void) {
  EXPECT_INST("add rax, rcx",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0x01, 0xC8);
  EXPECT_INST("sub r8, r9",
              x86_inst2(X86_SUB, x86_reg(X86_REG_R8, X86_WIDTH_64),
                        x86_reg(X86_REG_R9, X86_WIDTH_64)),
              0x4D, 0x29, 0xC8);
  EXPECT_INST("and rdx, rsi",
              x86_inst2(X86_AND, x86_reg(X86_REG_RDX, X86_WIDTH_64),
                        x86_reg(X86_REG_RSI, X86_WIDTH_64)),
              0x48, 0x21, 0xF2);
  EXPECT_INST("or rax, rbx",
              x86_inst2(X86_OR, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RBX, X86_WIDTH_64)),
              0x48, 0x09, 0xD8);
  EXPECT_INST("xor r10, r11",
              x86_inst2(X86_XOR, x86_reg(X86_REG_R10, X86_WIDTH_64),
                        x86_reg(X86_REG_R11, X86_WIDTH_64)),
              0x4D, 0x31, 0xDA);
  EXPECT_INST("cmp rdx, rsi",
              x86_inst2(X86_CMP, x86_reg(X86_REG_RDX, X86_WIDTH_64),
                        x86_reg(X86_REG_RSI, X86_WIDTH_64)),
              0x48, 0x39, 0xF2);
  EXPECT_INST("add eax, [rbx]",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 0)),
              0x03, 0x03);
  EXPECT_INST("add [rbx], eax",
              x86_inst2(X86_ADD, x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 0),
                        x86_reg(X86_REG_RAX, X86_WIDTH_32)),
              0x01, 0x03);
  EXPECT_INST("sub rax, [rsp]",
              x86_inst2(X86_SUB, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RSP, 0)),
              0x48, 0x2B, 0x04, 0x24);
  EXPECT_INST("add rax, -1",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(-1)),
              0x48, 0x83, 0xC0, 0xFF);
  EXPECT_INST("add rax, 127",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(127)),
              0x48, 0x83, 0xC0, 0x7F);
  EXPECT_INST("add rax, 128",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(128)),
              0x48, 0x81, 0xC0, 0x80, 0x00, 0x00, 0x00);
  EXPECT_INST("add rax, -129",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(-129)),
              0x48, 0x81, 0xC0, 0x7F, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("add rax, max s32",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(0x7FFFFFFF)),
              0x48, 0x81, 0xC0, 0xFF, 0xFF, 0xFF, 0x7F);
  EXPECT_INST("add rax, min s32",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(-2147483648LL)),
              0x48, 0x81, 0xC0, 0x00, 0x00, 0x00, 0x80);
  EXPECT_INST("add r8, -128",
              x86_inst2(X86_ADD, x86_reg(X86_REG_R8, X86_WIDTH_64),
                        x86_imm(-128)),
              0x49, 0x83, 0xC0, 0x80);
  EXPECT_INST("add r9d, 0x12345678",
              x86_inst2(X86_ADD, x86_reg(X86_REG_R9, X86_WIDTH_32),
                        x86_uimm(0x12345678)),
              0x41, 0x81, 0xC1, 0x78, 0x56, 0x34, 0x12);
  EXPECT_INST("and rcx, 0xffff",
              x86_inst2(X86_AND, x86_reg(X86_REG_RCX, X86_WIDTH_64),
                        x86_uimm(0xFFFF)),
              0x48, 0x81, 0xE1, 0xFF, 0xFF, 0x00, 0x00);
  EXPECT_INST("or byte [rax], 0x80",
              x86_inst2(X86_OR, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0),
                        x86_uimm(0x80)),
              0x80, 0x08, 0x80);
  EXPECT_INST("xor dword [rbx+rcx*2+4], 0x12345678",
              x86_inst2(X86_XOR,
                        x86_mem(X86_WIDTH_32, X86_REG_RBX, X86_REG_RCX, 2,
                                4),
                        x86_uimm(0x12345678)),
              0x81, 0x74, 0x4B, 0x04, 0x78, 0x56, 0x34, 0x12);
  EXPECT_INST("cmp qword [rax], 1",
              x86_inst2(X86_CMP, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_imm(1)),
              0x48, 0x83, 0x38, 0x01);
  EXPECT_INST("add eax, 0xffffffff",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0xFFFFFFFFULL)),
              0x81, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF);
  EXPECT_INST("add ax, -1",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_16),
                        x86_imm(-1)),
              0x66, 0x83, 0xC0, 0xFF);
  EXPECT_INST("add ax, 0xffff",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_16),
                        x86_uimm(0xFFFF)),
              0x66, 0x81, 0xC0, 0xFF, 0xFF);
  EXPECT_INST("add al, 0x80",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_8),
                        x86_uimm(0x80)),
              0x80, 0xC0, 0x80);
  EXPECT_INST("add spl, 1",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RSP, X86_WIDTH_8),
                        x86_imm(1)),
              0x40, 0x80, 0xC4, 0x01);
  EXPECT_INST("test rax, rcx",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0x85, 0xC8);
  EXPECT_INST("test r8b, al",
              x86_inst2(X86_TEST, x86_reg(X86_REG_R8, X86_WIDTH_8),
                        x86_reg(X86_REG_RAX, X86_WIDTH_8)),
              0x41, 0x84, 0xC0);
  EXPECT_INST("test spl, spl",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RSP, X86_WIDTH_8),
                        x86_reg(X86_REG_RSP, X86_WIDTH_8)),
              0x40, 0x84, 0xE4);
  EXPECT_INST("test rax, 1",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(1)),
              0x48, 0xF7, 0xC0, 0x01, 0x00, 0x00, 0x00);
  EXPECT_INST("test eax, 0x80000000",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0x80000000ULL)),
              0xF7, 0xC0, 0x00, 0x00, 0x00, 0x80);
  EXPECT_INST("test byte [rax], 0xff",
              x86_inst2(X86_TEST, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0),
                        x86_uimm(0xFF)),
              0xF6, 0x00, 0xFF);
  EXPECT_INST("test word [rax], 0xffff",
              x86_inst2(X86_TEST, x86_mem_base(X86_WIDTH_16, X86_REG_RAX, 0),
                        x86_uimm(0xFFFF)),
              0x66, 0xF7, 0x00, 0xFF, 0xFF);
  EXPECT_INST("test rdx, 0x12345678",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RDX, X86_WIDTH_64),
                        x86_uimm(0x12345678)),
              0x48, 0xF7, 0xC2, 0x78, 0x56, 0x34, 0x12);
}

static void test_imul_div_shift(void) {
  EXPECT_INST("imul rax, rcx",
              x86_inst2(X86_IMUL, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0x0F, 0xAF, 0xC1);
  EXPECT_INST("imul r8, [rbx+8]",
              x86_inst2(X86_IMUL, x86_reg(X86_REG_R8, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 8)),
              0x4C, 0x0F, 0xAF, 0x43, 0x08);
  EXPECT_INST("imul rax, rcx, 3",
              x86_inst3(X86_IMUL, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64), x86_imm(3)),
              0x48, 0x6B, 0xC1, 0x03);
  EXPECT_INST("imul r9, r10, 1000",
              x86_inst3(X86_IMUL, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_reg(X86_REG_R10, X86_WIDTH_64), x86_imm(1000)),
              0x4D, 0x69, 0xCA, 0xE8, 0x03, 0x00, 0x00);
  EXPECT_INST("imul rdx, 5",
              x86_inst2(X86_IMUL, x86_reg(X86_REG_RDX, X86_WIDTH_64),
                        x86_imm(5)),
              0x48, 0x6B, 0xD2, 0x05);
  EXPECT_INST("imul rax, rcx, -1",
              x86_inst3(X86_IMUL, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64), x86_imm(-1)),
              0x48, 0x6B, 0xC1, 0xFF);
  EXPECT_INST("imul rcx", x86_inst1(X86_IMUL, x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0xF7, 0xE9);
  EXPECT_INST("imul byte [rax]",
              x86_inst1(X86_IMUL, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0)),
              0xF6, 0x28);
  EXPECT_INST("idiv rcx", x86_inst1(X86_IDIV, x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0xF7, 0xF9);
  EXPECT_INST("div r8", x86_inst1(X86_DIV, x86_reg(X86_REG_R8, X86_WIDTH_64)),
              0x49, 0xF7, 0xF0);
  EXPECT_INST("div byte [rax]",
              x86_inst1(X86_DIV, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0)),
              0xF6, 0x30);
  EXPECT_INST("idiv dword [rbx]",
              x86_inst1(X86_IDIV,
                        x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 0)),
              0xF7, 0x3B);
  EXPECT_INST("neg qword [rax]",
              x86_inst1(X86_NEG, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0)),
              0x48, 0xF7, 0x18);
  EXPECT_INST("neg eax", x86_inst1(X86_NEG, x86_reg(X86_REG_RAX, X86_WIDTH_32)),
              0xF7, 0xD8);
  EXPECT_INST("not sil", x86_inst1(X86_NOT, x86_reg(X86_REG_RSI, X86_WIDTH_8)),
              0x40, 0xF6, 0xD6);
  EXPECT_INST("not r9d", x86_inst1(X86_NOT, x86_reg(X86_REG_R9, X86_WIDTH_32)),
              0x41, 0xF7, 0xD1);
  EXPECT_INST("shl rax, 1",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(1)),
              0x48, 0xC1, 0xE0, 0x01);
  EXPECT_INST("shr r8d, 3",
              x86_inst2(X86_SHR, x86_reg(X86_REG_R8, X86_WIDTH_32),
                        x86_imm(3)),
              0x41, 0xC1, 0xE8, 0x03);
  EXPECT_INST("sar rax, 63",
              x86_inst2(X86_SAR, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm(63)),
              0x48, 0xC1, 0xF8, 0x3F);
  EXPECT_INST("shl eax, 255",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(255)),
              0xC1, 0xE0, 0xFF);
  EXPECT_INST("sar qword [rsp+8], cl",
              x86_inst2(X86_SAR,
                        x86_mem_base(X86_WIDTH_64, X86_REG_RSP, 8),
                        x86_reg(X86_REG_RCX, X86_WIDTH_8)),
              0x48, 0xD3, 0x7C, 0x24, 0x08);
  EXPECT_INST("shl byte [rax], 1",
              x86_inst2(X86_SHL, x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0),
                        x86_imm(1)),
              0xC0, 0x20, 0x01);
  EXPECT_INST("shr spl, cl",
              x86_inst2(X86_SHR, x86_reg(X86_REG_RSP, X86_WIDTH_8),
                        x86_reg(X86_REG_RCX, X86_WIDTH_8)),
              0x40, 0xD2, 0xEC);
  EXPECT_INST("shl r9, cl",
              x86_inst2(X86_SHL, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_8)),
              0x49, 0xD3, 0xE1);
}

static void test_inc_dec_nop_leave(void) {
  const uint8_t want[] = {
      0x48, 0xFF, 0xC0,                       /* inc rax */
      0x48, 0xFF, 0xC8,                       /* dec rax */
      0x49, 0xFF, 0xC0,                       /* inc r8 */
      0x66, 0x41, 0xFF, 0xCF,                 /* dec r15w */
      0x40, 0xFE, 0xC6,                       /* inc sil */
      0x66, 0xFF, 0x00,                       /* inc word [rax] */
      0xFF, 0x43, 0x08,                       /* inc dword [rbx+8] */
      0x90,                                   /* nop */
      0xC9,                                   /* leave */
      0x48, 0xFF, 0x0D, 0x00, 0x00, 0x00, 0x00, /* dec qword [rip+foo] */
  };
  X86Encoder *enc = x86_encoder_new();
  const X86Reloc *r;
  assert(enc != NULL);
  assert(x86_emit_inc_dec(enc, x86_reg(X86_REG_RAX, X86_WIDTH_64), 0) == 0);
  assert(x86_emit_inc_dec(enc, x86_reg(X86_REG_RAX, X86_WIDTH_64), 1) == 0);
  assert(x86_emit_inc_dec(enc, x86_reg(X86_REG_R8, X86_WIDTH_64), 0) == 0);
  assert(x86_emit_inc_dec(enc, x86_reg(X86_REG_R15, X86_WIDTH_16), 1) == 0);
  assert(x86_emit_inc_dec(enc, x86_reg(X86_REG_RSI, X86_WIDTH_8), 0) == 0);
  assert(x86_emit_inc_dec(enc, x86_mem_base(X86_WIDTH_16, X86_REG_RAX, 0),
                          0) == 0);
  assert(x86_emit_inc_dec(enc, x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 8),
                          0) == 0);
  assert(x86_emit_nop(enc) == 0);
  assert(x86_emit_leave(enc) == 0);
  assert(x86_emit_inc_dec(enc, x86_rip_sym(X86_WIDTH_64, "foo", 0), 1) == 0);
  assert(x86_encoder_finish(enc) == 0);
  check_bytes("inc/dec/nop/leave bytes", x86_encoder_code(enc),
              x86_encoder_code_size(enc), want, sizeof want);
  assert(x86_encoder_reloc_count(enc) == 1);
  r = x86_encoder_reloc(enc, 0);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 27 &&
         r->addend == -4 && strcmp(r->symbol, "foo") == 0);
  x86_encoder_free(enc);

  /* XMM destination is rejected and the encoder stays failed afterwards. */
  {
    X86Encoder *e2 = x86_encoder_new();
    assert(e2 != NULL);
    assert(x86_emit_inc_dec(e2, x86_reg(X86_REG_XMM0, X86_WIDTH_64), 0) == -1);
    assert(x86_encoder_error(e2)[0] != '\0');
    assert(x86_emit_inc_dec(e2, x86_reg(X86_REG_RAX, X86_WIDTH_64), 0) == -1);
    assert(x86_emit_nop(e2) == -1);
    assert(x86_emit_leave(e2) == -1);
    x86_encoder_free(e2);
  }

  assert(x86_emit_nop(NULL) == -1);
  assert(x86_emit_leave(NULL) == -1);
  assert(x86_emit_inc_dec(NULL, x86_reg(X86_REG_RAX, X86_WIDTH_64), 0) == -1);
  /* An encoder's null-check failure path is not reachable here; verify the
   * failure latch with an invalid operand instead. */
  {
    X86Encoder *e3 = x86_encoder_new();
    assert(e3 != NULL);
    assert(x86_emit_inc_dec(e3, x86_reg(X86_REG_XMM3, X86_WIDTH_64), 1) == -1);
    assert(x86_encoder_error(e3)[0] != '\0');
    x86_encoder_free(e3);
  }
}

static void test_extend_lea_xchg_stack(void) {
  EXPECT_INST("movzx eax, byte [rbx]",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_8, X86_REG_RBX, 0)),
              0x0F, 0xB6, 0x03);
  EXPECT_INST("movzx rax, cl",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_8)),
              0x48, 0x0F, 0xB6, 0xC1);
  EXPECT_INST("movzx r8w, r9b",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_R8, X86_WIDTH_16),
                        x86_reg(X86_REG_R9, X86_WIDTH_8)),
              0x66, 0x45, 0x0F, 0xB6, 0xC1);
  EXPECT_INST("movzx eax, sil",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_RSI, X86_WIDTH_8)),
              0x40, 0x0F, 0xB6, 0xC6);
  EXPECT_INST("movzx eax, word [rbp]",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_16, X86_REG_RBP, 0)),
              0x0F, 0xB7, 0x45, 0x00);
  EXPECT_INST("movsx rax, byte [rbx]",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_8, X86_REG_RBX, 0)),
              0x48, 0x0F, 0xBE, 0x03);
  EXPECT_INST("movsx eax, r9w",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_R9, X86_WIDTH_16)),
              0x41, 0x0F, 0xBF, 0xC1);
  EXPECT_INST("movsx rax, ecx",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_32)),
              0x48, 0x63, 0xC1);
  EXPECT_INST("movsx r9, r10d",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_reg(X86_REG_R10, X86_WIDTH_32)),
              0x4D, 0x63, 0xCA);
  EXPECT_INST("movsx r8w, sil",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_R8, X86_WIDTH_16),
                        x86_reg(X86_REG_RSI, X86_WIDTH_8)),
              0x66, 0x44, 0x0F, 0xBE, 0xC6);
  EXPECT_INST("lea rax, [rbx+rcx*4+8]",
              x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RBX, X86_REG_RCX, 4,
                                8)),
              0x48, 0x8D, 0x44, 0x8B, 0x08);
  EXPECT_INST("lea r8d, [r9+r10*8-4]",
              x86_inst2(X86_LEA, x86_reg(X86_REG_R8, X86_WIDTH_32),
                        x86_mem(X86_WIDTH_64, X86_REG_R9, X86_REG_R10, 8,
                                -4)),
              0x47, 0x8D, 0x44, 0xD1, 0xFC);
  EXPECT_INST("xchg rax, rbx",
              x86_inst2(X86_XCHG, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RBX, X86_WIDTH_64)),
              0x48, 0x87, 0xD8);
  EXPECT_INST("xchg [rax], rcx",
              x86_inst2(X86_XCHG, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)),
              0x48, 0x87, 0x08);
  EXPECT_INST("xchg r9, [rbp]",
              x86_inst2(X86_XCHG, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 0)),
              0x4C, 0x87, 0x4D, 0x00);
  EXPECT_INST("xchg spl, al",
              x86_inst2(X86_XCHG, x86_reg(X86_REG_RSP, X86_WIDTH_8),
                        x86_reg(X86_REG_RAX, X86_WIDTH_8)),
              0x40, 0x86, 0xC4);
  EXPECT_INST("push rbp", x86_inst1(X86_PUSH, x86_reg(X86_REG_RBP, X86_WIDTH_64)),
              0x55);
  EXPECT_INST("push r12", x86_inst1(X86_PUSH, x86_reg(X86_REG_R12, X86_WIDTH_64)),
              0x41, 0x54);
  EXPECT_INST("pop r15", x86_inst1(X86_POP, x86_reg(X86_REG_R15, X86_WIDTH_64)),
              0x41, 0x5F);
  EXPECT_INST("push r8w", x86_inst1(X86_PUSH, x86_reg(X86_REG_R8, X86_WIDTH_16)),
              0x66, 0x41, 0x50);
  EXPECT_INST("pop r9w", x86_inst1(X86_POP, x86_reg(X86_REG_R9, X86_WIDTH_16)),
              0x66, 0x41, 0x59);
  EXPECT_INST("push qword [rax]",
              x86_inst1(X86_PUSH, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0)),
              0xFF, 0x30);
  EXPECT_INST("push qword [rsp]",
              x86_inst1(X86_PUSH, x86_mem_base(X86_WIDTH_64, X86_REG_RSP, 0)),
              0xFF, 0x34, 0x24);
  EXPECT_INST("pop qword [rbp]",
              x86_inst1(X86_POP, x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 0)),
              0x8F, 0x45, 0x00);
  EXPECT_INST("push -1", x86_inst1(X86_PUSH, x86_imm(-1)), 0x6A, 0xFF);
  EXPECT_INST("push 127", x86_inst1(X86_PUSH, x86_uimm(127)), 0x6A, 0x7F);
  EXPECT_INST("push -129", x86_inst1(X86_PUSH, x86_imm(-129)), 0x68, 0x7F, 0xFF,
              0xFF, 0xFF);
  EXPECT_INST("push 128", x86_inst1(X86_PUSH, x86_uimm(128)), 0x68, 0x80, 0x00,
              0x00, 0x00);
  EXPECT_INST("push -2147483648",
              x86_inst1(X86_PUSH, x86_imm(-2147483648LL)), 0x68, 0x00, 0x00,
              0x00, 0x80);
  EXPECT_INST("cqo", x86_inst0(X86_CQO), 0x48, 0x99);
  EXPECT_INST("cdq", x86_inst0(X86_CDQ), 0x99);
  EXPECT_INST("ret", x86_inst0(X86_RET), 0xC3);
  EXPECT_INST("ret 16", x86_inst1(X86_RET, x86_uimm(16)), 0xC2, 0x10, 0x00);
  EXPECT_INST("ret 65535", x86_inst1(X86_RET, x86_uimm(65535)), 0xC2, 0xFF,
              0xFF);
}

static void test_sse(void) {
  EXPECT_INST("movss xmm0, xmm1",
              x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0xF3, 0x0F, 0x10, 0xC1);
  EXPECT_INST("movss xmm0, [rbx]",
              x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 0)),
              0xF3, 0x0F, 0x10, 0x03);
  EXPECT_INST("movss [rbx], xmm0",
              x86_inst2(X86_MOVSS, x86_mem_base(X86_WIDTH_32, X86_REG_RBX, 0),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_32)),
              0xF3, 0x0F, 0x11, 0x03);
  EXPECT_INST("movss xmm8, xmm9",
              x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM8, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM9, X86_WIDTH_32)),
              0xF3, 0x45, 0x0F, 0x10, 0xC1);
  EXPECT_INST("movss xmm0, [r12+r13*4+8]",
              x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_mem(X86_WIDTH_32, X86_REG_R12, X86_REG_R13, 4,
                                8)),
              0xF3, 0x43, 0x0F, 0x10, 0x44, 0xAC, 0x08);
  EXPECT_INST("movsd xmm0, [rbp]",
              x86_inst2(X86_MOVSD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBP, 0)),
              0xF2, 0x0F, 0x10, 0x45, 0x00);
  EXPECT_INST("movsd xmm15, [r12+r13*4+8]",
              x86_inst2(X86_MOVSD, x86_reg(X86_REG_XMM15, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_R12, X86_REG_R13, 4,
                                8)),
              0xF2, 0x47, 0x0F, 0x10, 0x7C, 0xAC, 0x08);
  EXPECT_INST("movsd [rsp], xmm15",
              x86_inst2(X86_MOVSD, x86_mem_base(X86_WIDTH_64, X86_REG_RSP, 0),
                        x86_reg(X86_REG_XMM15, X86_WIDTH_64)),
              0xF2, 0x44, 0x0F, 0x11, 0x3C, 0x24);
  EXPECT_INST("movsd xmm8, xmm9",
              x86_inst2(X86_MOVSD, x86_reg(X86_REG_XMM8, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM9, X86_WIDTH_64)),
              0xF2, 0x45, 0x0F, 0x10, 0xC1);
  EXPECT_INST("addss xmm0, xmm1",
              x86_inst2(X86_ADDSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0xF3, 0x0F, 0x58, 0xC1);
  EXPECT_INST("subss xmm0, [rax]",
              x86_inst2(X86_SUBSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_32, X86_REG_RAX, 0)),
              0xF3, 0x0F, 0x5C, 0x00);
  EXPECT_INST("mulss xmm8, xmm9",
              x86_inst2(X86_MULSS, x86_reg(X86_REG_XMM8, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM9, X86_WIDTH_32)),
              0xF3, 0x45, 0x0F, 0x59, 0xC1);
  EXPECT_INST("divss xmm0, xmm1",
              x86_inst2(X86_DIVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0xF3, 0x0F, 0x5E, 0xC1);
  EXPECT_INST("addsd xmm0, xmm1",
              x86_inst2(X86_ADDSD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_64)),
              0xF2, 0x0F, 0x58, 0xC1);
  EXPECT_INST("subsd xmm0, [rax]",
              x86_inst2(X86_SUBSD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0)),
              0xF2, 0x0F, 0x5C, 0x00);
  EXPECT_INST("mulsd xmm8, xmm9",
              x86_inst2(X86_MULSD, x86_reg(X86_REG_XMM8, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM9, X86_WIDTH_64)),
              0xF2, 0x45, 0x0F, 0x59, 0xC1);
  EXPECT_INST("ucomiss xmm0, xmm1",
              x86_inst2(X86_UCOMISS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0x0F, 0x2E, 0xC1);
  EXPECT_INST("ucomiss xmm0, [rax]",
              x86_inst2(X86_UCOMISS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_32, X86_REG_RAX, 0)),
              0x0F, 0x2E, 0x00);
  EXPECT_INST("ucomisd xmm0, xmm1",
              x86_inst2(X86_UCOMISD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_64)),
              0x66, 0x0F, 0x2E, 0xC1);
  EXPECT_INST("ucomisd xmm15, [r12]",
              x86_inst2(X86_UCOMISD, x86_reg(X86_REG_XMM15, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_R12, 0)),
              0x66, 0x45, 0x0F, 0x2E, 0x3C, 0x24);
  EXPECT_INST("cvtsi2ss xmm0, eax",
              x86_inst2(X86_CVTSI2SS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_RAX, X86_WIDTH_32)),
              0xF3, 0x0F, 0x2A, 0xC0);
  EXPECT_INST("cvtsi2ss xmm8, r9d",
              x86_inst2(X86_CVTSI2SS, x86_reg(X86_REG_XMM8, X86_WIDTH_32),
                        x86_reg(X86_REG_R9, X86_WIDTH_32)),
              0xF3, 0x45, 0x0F, 0x2A, 0xC1);
  EXPECT_INST("cvtsi2sd xmm0, rax",
              x86_inst2(X86_CVTSI2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_RAX, X86_WIDTH_64)),
              0xF2, 0x48, 0x0F, 0x2A, 0xC0);
  EXPECT_INST("cvtsi2sd xmm0, [rbx]",
              x86_inst2(X86_CVTSI2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 0)),
              0xF2, 0x48, 0x0F, 0x2A, 0x03);
  EXPECT_INST("cvtsi2sd xmm0, r8d",
              x86_inst2(X86_CVTSI2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_R8, X86_WIDTH_32)),
              0xF2, 0x41, 0x0F, 0x2A, 0xC0);
  EXPECT_INST("cvtsi2sd xmm0, r9",
              x86_inst2(X86_CVTSI2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_R9, X86_WIDTH_64)),
              0xF2, 0x49, 0x0F, 0x2A, 0xC1);
  EXPECT_INST("cvttss2si eax, xmm0",
              x86_inst2(X86_CVTTSS2SI, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_32)),
              0xF3, 0x0F, 0x2C, 0xC0);
  EXPECT_INST("cvttss2si rax, xmm0",
              x86_inst2(X86_CVTTSS2SI, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_32)),
              0xF3, 0x48, 0x0F, 0x2C, 0xC0);
  EXPECT_INST("cvttsd2si rax, xmm0",
              x86_inst2(X86_CVTTSD2SI, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_64)),
              0xF2, 0x48, 0x0F, 0x2C, 0xC0);
  EXPECT_INST("cvtss2si eax, xmm1",
              x86_inst2(X86_CVTSS2SI, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0xF3, 0x0F, 0x2D, 0xC1);
  EXPECT_INST("cvtsd2si r9, xmm0",
              x86_inst2(X86_CVTSD2SI, x86_reg(X86_REG_R9, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_64)),
              0xF2, 0x4C, 0x0F, 0x2D, 0xC8);
  EXPECT_INST("cvtss2sd xmm0, xmm1",
              x86_inst2(X86_CVTSS2SD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)),
              0xF3, 0x0F, 0x5A, 0xC1);
  EXPECT_INST("cvtsd2ss xmm8, [rax]",
              x86_inst2(X86_CVTSD2SS, x86_reg(X86_REG_XMM8, X86_WIDTH_32),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0)),
              0xF2, 0x44, 0x0F, 0x5A, 0x00);
  EXPECT_INST("xorps xmm0, xmm0",
              x86_inst2(X86_XORPS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_32)),
              0x0F, 0x57, 0xC0);
  EXPECT_INST("xorpd xmm0, xmm0",
              x86_inst2(X86_XORPD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM0, X86_WIDTH_64)),
              0x66, 0x0F, 0x57, 0xC0);
  EXPECT_INST("xorpd xmm8, xmm8",
              x86_inst2(X86_XORPD, x86_reg(X86_REG_XMM8, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM8, X86_WIDTH_64)),
              0x66, 0x45, 0x0F, 0x57, 0xC0);
}

static void test_setcc_and_labels(void) {
  EXPECT_INST("sete al",
              x86_inst_cc(X86_SETCC, X86_CC_E,
                          x86_reg(X86_REG_RAX, X86_WIDTH_8)),
              0x0F, 0x94, 0xC0);
  EXPECT_INST("setne spl",
              x86_inst_cc(X86_SETCC, X86_CC_NE,
                          x86_reg(X86_REG_RSP, X86_WIDTH_8)),
              0x40, 0x0F, 0x95, 0xC4);
  EXPECT_INST("setl r8b",
              x86_inst_cc(X86_SETCC, X86_CC_L,
                          x86_reg(X86_REG_R8, X86_WIDTH_8)),
              0x41, 0x0F, 0x9C, 0xC0);
  EXPECT_INST("setg byte [rax]",
              x86_inst_cc(X86_SETCC, X86_CC_G,
                          x86_mem_base(X86_WIDTH_8, X86_REG_RAX, 0)),
              0x0F, 0x9F, 0x00);

  {
    const uint8_t want[] = {
        0xB8, 0x01, 0x00, 0x00, 0x00, /* mov eax, 1 */
        0x0F, 0x84, 0x13, 0x00, 0x00, 0x00, /* je fwd (+19) */
        0xE9, 0xF0, 0xFF, 0xFF, 0xFF, /* jmp top (-16) */
        0x0F, 0x85, 0xEA, 0xFF, 0xFF, 0xFF, /* jne top (-22) */
        0xE9, 0x03, 0x00, 0x00, 0x00, /* jmp fwd (+3) */
        0x83, 0xC0, 0x01, /* add eax, 1 */
        0xE8, 0xDD, 0xFF, 0xFF, 0xFF, /* call top (-35) */
        0xC3 /* ret */
    };
    X86Encoder *enc = x86_encoder_new();
    assert(enc != NULL);
    assert(x86_label_define(enc, "top") == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_MOV,
                              .dst = x86_reg(X86_REG_RAX, X86_WIDTH_32),
                              .src = x86_imm(1)}) == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_JCC,
                              .cc = X86_CC_E,
                              .dst = x86_label("fwd")}) == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_JMP,
                              .dst = x86_label("top")}) == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_JCC,
                              .cc = X86_CC_NE,
                              .dst = x86_label("top")}) == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_JMP,
                              .dst = x86_label("fwd")}) == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_ADD,
                              .dst = x86_reg(X86_REG_RAX, X86_WIDTH_32),
                              .src = x86_imm(1)}) == 0);
    assert(x86_label_define(enc, "fwd") == 0);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_CALL,
                              .dst = x86_label("top")}) == 0);
    assert(x86_emit(enc, &(X86Inst){.op = X86_RET}) == 0);
    assert(x86_encoder_finish(enc) == 0);
    check_bytes("labels forward/backward", x86_encoder_code(enc),
                x86_encoder_code_size(enc), want, sizeof want);
    assert(x86_encoder_finish(enc) == 0);
    /* Emitting after finish must fail without changing the code. */
    assert(x86_emit(enc, &(X86Inst){.op = X86_RET}) == -1);
    assert(x86_encoder_code_size(enc) == sizeof want);
    x86_encoder_free(enc);
  }

  {
    X86Encoder *enc = x86_encoder_new();
    assert(enc != NULL);
    assert(x86_label_define(enc, "a") == 0);
    assert(x86_label_define(enc, "a") == -1);
    assert(x86_encoder_error(enc)[0] != '\0');
    x86_encoder_free(enc);
  }
  {
    X86Encoder *enc = x86_encoder_new();
    assert(enc != NULL);
    assert(x86_emit(enc, &(X86Inst){.op = X86_JMP,
                                    .dst = x86_label("missing")}) == 0);
    assert(x86_encoder_finish(enc) == -1);
    assert(strstr(x86_encoder_error(enc), "missing") != NULL);
    x86_encoder_free(enc);
  }
}

static void test_relocations(void) {
  const uint8_t want[] = {
      0xE8, 0x00, 0x00, 0x00, 0x00, /* call foo */
      0xE9, 0x00, 0x00, 0x00, 0x00, /* jmp bar+12 */
      0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* mov rax, data+16 */
      0x4C, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00, /* mov r9, [rip+ext+8] */
      0x48, 0xC7, 0x05, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, /* mov qword [rip+ext2], 1 */
      0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00, /* lea rax, [rip+sym3] */
      0x48, 0x83, 0x05, 0x00, 0x00, 0x00, 0x00, 0x01, /* add qword [rip+sym4], 1 */
      0xF2, 0x44, 0x0F, 0x2C, 0x05, 0x00, 0x00, 0x00, 0x00 /* cvttsd2si r8d, [rip+sym5] */
  };
  X86Encoder *enc = x86_encoder_new();
  const X86Reloc *r;
  assert(enc != NULL);
  assert(x86_emit(enc, &(X86Inst){.op = X86_CALL,
                                  .dst = x86_symbol("foo", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){.op = X86_JMP,
                                  .dst = x86_symbol("bar", 12)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                            .src = x86_symbol("data", 16)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_reg(X86_REG_R9, X86_WIDTH_64),
                            .src = x86_rip_sym(X86_WIDTH_64, "ext", 8)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_rip_sym(X86_WIDTH_64, "ext2", 0),
                            .src = x86_imm(1)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                            .src = x86_rip_sym(X86_WIDTH_64, "sym3", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_ADD,
                            .dst = x86_rip_sym(X86_WIDTH_64, "sym4", 0),
                            .src = x86_imm(1)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_CVTTSD2SI,
                            .dst = x86_reg(X86_REG_R8, X86_WIDTH_32),
                            .src = x86_rip_sym(X86_WIDTH_64, "sym5", 0)}) == 0);
  assert(x86_encoder_finish(enc) == 0);
  check_bytes("relocation bytes", x86_encoder_code(enc),
              x86_encoder_code_size(enc), want, sizeof want);
  assert(x86_encoder_reloc_count(enc) == 8);
  assert(x86_encoder_relocs(enc) != NULL);
  assert(x86_encoder_reloc(enc, 8) == NULL);

  r = x86_encoder_reloc(enc, 0);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 1 &&
         r->addend == -4 && strcmp(r->symbol, "foo") == 0);
  r = x86_encoder_reloc(enc, 1);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 6 &&
         r->addend == 8 && strcmp(r->symbol, "bar") == 0);
  r = x86_encoder_reloc(enc, 2);
  assert(r != NULL && r->kind == X86_RELOC_ABSOLUTE64 && r->offset == 12 &&
         r->addend == 16 && strcmp(r->symbol, "data") == 0);
  r = x86_encoder_reloc(enc, 3);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 23 &&
         r->addend == 4 && strcmp(r->symbol, "ext") == 0);
  r = x86_encoder_reloc(enc, 4);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 30 &&
         r->addend == -8 && strcmp(r->symbol, "ext2") == 0);
  r = x86_encoder_reloc(enc, 5);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 41 &&
         r->addend == -4 && strcmp(r->symbol, "sym3") == 0);
  r = x86_encoder_reloc(enc, 6);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 48 &&
         r->addend == -5 && strcmp(r->symbol, "sym4") == 0);
  r = x86_encoder_reloc(enc, 7);
  assert(r != NULL && r->kind == X86_RELOC_PCREL32 && r->offset == 58 &&
         r->addend == -4 && strcmp(r->symbol, "sym5") == 0);
  x86_encoder_free(enc);

  {
    X86Encoder *e2 = x86_encoder_new();
    const uint8_t want2[] = {
        0x49, 0xBA, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x0F, 0x85, 0x00, 0x00, 0x00, 0x00};
    const X86Reloc *r2;
    assert(e2 != NULL);
    assert(x86_emit(e2, &(X86Inst){
                              .op = X86_MOV,
                              .dst = x86_reg(X86_REG_R10, X86_WIDTH_64),
                              .src = x86_symbol("data2", -4)}) == 0);
    assert(x86_emit(e2, &(X86Inst){
                              .op = X86_JCC,
                              .cc = X86_CC_NE,
                              .dst = x86_symbol("far", 0)}) == 0);
    assert(x86_encoder_finish(e2) == 0);
    check_bytes("abs64 high reg and jcc symbol", x86_encoder_code(e2),
                x86_encoder_code_size(e2), want2, sizeof want2);
    assert(x86_encoder_reloc_count(e2) == 2);
    r2 = x86_encoder_reloc(e2, 0);
    assert(r2 != NULL && r2->kind == X86_RELOC_ABSOLUTE64 && r2->offset == 2 &&
           r2->addend == -4 && strcmp(r2->symbol, "data2") == 0);
    r2 = x86_encoder_reloc(e2, 1);
    assert(r2 != NULL && r2->kind == X86_RELOC_PCREL32 && r2->offset == 12 &&
           r2->addend == -4 && strcmp(r2->symbol, "far") == 0);
    x86_encoder_free(e2);
  }
}

static void test_tls_addressing(void) {
  const uint8_t want_lea[] = {
      0x64, 0x4C, 0x8B, 0x14, 0x25, 0x00, 0x00, 0x00, 0x00, /* mov r10, fs:0 */
      0x4D, 0x8D, 0x94, 0x24, 0x00, 0x00, 0x00, 0x00, /* lea r10, [r12+sym@tpoff] */
      0x4D, 0x8D, 0x8C, 0x24, 0x00, 0x00, 0x00, 0x00 /* lea r9, [r12+sym2@tpoff+16] */
  };
  X86Encoder *enc = x86_encoder_new();
  const X86Reloc *r;
  X86Op fs_op;
  X86Op bad_seg;
  assert(enc != NULL);
  EXPECT_INST("mov rax, fs:[0]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_fs_base(X86_WIDTH_64, 0)),
              0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_reg(X86_REG_R10, X86_WIDTH_64),
                            .src = x86_fs_base(X86_WIDTH_64, 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_R10, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_R12,
                                                 "sym", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_R9, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_R12,
                                                 "sym2", 16)}) == 0);
  assert(x86_encoder_finish(enc) == 0);
  check_bytes("fs base and tpoff lea bytes", x86_encoder_code(enc),
              x86_encoder_code_size(enc), want_lea, sizeof want_lea);
  assert(x86_encoder_reloc_count(enc) == 2);
  r = x86_encoder_reloc(enc, 0);
  assert(r != NULL && r->kind == X86_RELOC_TPOFFSET32 && r->offset == 13 &&
         r->addend == 0 && strcmp(r->symbol, "sym") == 0);
  r = x86_encoder_reloc(enc, 1);
  assert(r != NULL && r->kind == X86_RELOC_TPOFFSET32 && r->offset == 21 &&
         r->addend == 16 && strcmp(r->symbol, "sym2") == 0);
  x86_encoder_free(enc);

  /* FS override across widths and base-relative addressing. */
  fs_op = x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 8);
  fs_op.u.mem.seg = X86_SEG_FS;
  EXPECT_INST("mov rax, fs:[rbx+8]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64), fs_op),
              0x64, 0x48, 0x8B, 0x43, 0x08);
  fs_op = x86_mem_base(X86_WIDTH_16, X86_REG_RBX, 0);
  fs_op.u.mem.seg = X86_SEG_FS;
  EXPECT_INST("mov ax, fs:[rbx]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_16), fs_op),
              0x64, 0x66, 0x8B, 0x03);
  EXPECT_INST("mov eax, fs:[0x10]",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_fs_base(X86_WIDTH_32, 0x10)),
              0x64, 0x8B, 0x04, 0x25, 0x10, 0x00, 0x00, 0x00);
  EXPECT_INST("mov byte fs:[0x10], al",
              x86_inst2(X86_MOV, x86_fs_base(X86_WIDTH_8, 0x10),
                        x86_reg(X86_REG_RAX, X86_WIDTH_8)),
              0x64, 0x88, 0x04, 0x25, 0x10, 0x00, 0x00, 0x00);
  fs_op = x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 8);
  fs_op.u.mem.seg = X86_SEG_FS;
  EXPECT_INST("push qword fs:[rbx+8]",
              x86_inst1(X86_PUSH, fs_op), 0x64, 0xFF, 0x73, 0x08);

  /* TPOFF disp32 in every base form and both load/store directions. */
  enc = x86_encoder_new();
  assert(enc != NULL);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_RBP,
                                                 "sym", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_RSP,
                                                 "sym", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_R13,
                                                 "sym", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_reg(X86_REG_RCX, X86_WIDTH_64),
                            .src = x86_tpoff_sym(X86_WIDTH_64, X86_REG_RBX,
                                                 "sym", 0)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_tpoff_sym(X86_WIDTH_64, X86_REG_RCX,
                                                 "sym", 0),
                            .src = x86_reg(X86_REG_RDX, X86_WIDTH_64)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_LEA,
                            .dst = x86_reg(X86_REG_RAX, X86_WIDTH_32),
                            .src = x86_tpoff_sym(X86_WIDTH_32, X86_REG_R12,
                                                 "sym", 0)}) == 0);
  assert(x86_encoder_finish(enc) == 0);
  {
    const uint8_t want_forms[] = {
        0x48, 0x8D, 0x85, 0x00, 0x00, 0x00, 0x00, /* lea rax, [rbp+tpoff] */
        0x48, 0x8D, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00, /* rsp */
        0x49, 0x8D, 0x85, 0x00, 0x00, 0x00, 0x00, /* r13 */
        0x48, 0x8B, 0x8B, 0x00, 0x00, 0x00, 0x00, /* mov rcx, [rbx+tpoff] */
        0x48, 0x89, 0x91, 0x00, 0x00, 0x00, 0x00, /* mov [rcx+tpoff], rdx */
        0x41, 0x8D, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00 /* lea eax, r12 */
    };
    static const size_t want_offsets[] = {3, 11, 18, 25, 32, 40};
    size_t i;
    check_bytes("tpoff base forms", x86_encoder_code(enc),
                x86_encoder_code_size(enc), want_forms, sizeof want_forms);
    assert(x86_encoder_reloc_count(enc) == 6);
    for (i = 0; i < 6; i++) {
      r = x86_encoder_reloc(enc, i);
      assert(r != NULL && r->kind == X86_RELOC_TPOFFSET32 &&
             r->offset == want_offsets[i] && r->addend == 0 &&
             strcmp(r->symbol, "sym") == 0);
    }
  }
  x86_encoder_free(enc);

  /* disp32 reloc with trailing imm32: the TPOFF addend is the user's
   * addend, with no instruction-length adjustment. */
  enc = x86_encoder_new();
  assert(enc != NULL);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_tpoff_sym(X86_WIDTH_32, X86_REG_RAX,
                                                 "sym", 0),
                            .src = x86_uimm(7)}) == 0);
  assert(x86_emit(enc, &(X86Inst){
                            .op = X86_MOV,
                            .dst = x86_tpoff_sym(X86_WIDTH_64, X86_REG_RBX,
                                                 "sym2", -8),
                            .src = x86_imm(-1)}) == 0);
  assert(x86_encoder_finish(enc) == 0);
  {
    const uint8_t want_imm[] = {
        0xC7, 0x80, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00,
        0x00, /* mov dword [rax+sym@tpoff], 7 */
        0x48, 0xC7, 0x83, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
        0xFF, 0xFF /* mov qword [rbx+sym2@tpoff-8], -1 */
    };
    check_bytes("tpoff with trailing imm32", x86_encoder_code(enc),
                x86_encoder_code_size(enc), want_imm, sizeof want_imm);
    assert(x86_encoder_reloc_count(enc) == 2);
    r = x86_encoder_reloc(enc, 0);
    assert(r != NULL && r->kind == X86_RELOC_TPOFFSET32 && r->offset == 2 &&
           r->addend == 0 && strcmp(r->symbol, "sym") == 0);
    r = x86_encoder_reloc(enc, 1);
    assert(r != NULL && r->kind == X86_RELOC_TPOFFSET32 && r->offset == 13 &&
           r->addend == -8 && strcmp(r->symbol, "sym2") == 0);
  }
  x86_encoder_free(enc);

  /* TLS operand error paths must fail closed. */
  bad_seg = x86_fs_base(X86_WIDTH_64, 0);
  bad_seg.u.mem.seg = (X86Seg)2;
  expect_fail("unsupported segment override",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64), bad_seg));
  expect_fail("tpoff none base",
              x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_tpoff_sym(X86_WIDTH_64, X86_REG_NONE, "sym", 0)));
  expect_fail("tpoff xmm base",
              x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_tpoff_sym(X86_WIDTH_64, X86_REG_XMM3, "sym", 0)));
  expect_fail("tpoff empty name",
              x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_tpoff_sym(X86_WIDTH_64, X86_REG_RAX, "", 0)));
  expect_fail("mov tpoff mem, mem",
              x86_inst2(X86_MOV,
                        x86_tpoff_sym(X86_WIDTH_64, X86_REG_RAX, "sym", 0),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 0)));
}

static void test_fences_and_timestamps(void) {
  EXPECT_INST("lfence", x86_inst0(X86_LFENCE), 0x0F, 0xAE, 0xE8);
  EXPECT_INST("mfence", x86_inst0(X86_MFENCE), 0x0F, 0xAE, 0xF0);
  EXPECT_INST("sfence", x86_inst0(X86_SFENCE), 0x0F, 0xAE, 0xF8);
  EXPECT_INST("pause", x86_inst0(X86_PAUSE), 0xF3, 0x90);
  EXPECT_INST("rdtsc", x86_inst0(X86_RDTSC), 0x0F, 0x31);
  EXPECT_INST("rdtscp", x86_inst0(X86_RDTSCP), 0x0F, 0x01, 0xF9);
  expect_fail("lfence with operand",
              x86_inst1(X86_LFENCE, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
  expect_fail("pause with operand",
              x86_inst1(X86_PAUSE, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
  expect_fail("rdtsc with operand",
              x86_inst1(X86_RDTSC, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
  expect_fail("rdtscp with operand",
              x86_inst1(X86_RDTSCP, x86_reg(X86_REG_RAX, X86_WIDTH_64)));
}

static void test_errors(void) {
  expect_fail("mov qword [rax], 0x80000000",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_uimm(0x80000000ULL)));
  expect_fail("mov qword [rax], int64 min",
              x86_inst2(X86_MOV, x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_imm((-9223372036854775807LL - 1))));
  expect_fail("add rax, 0x80000000",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_uimm(0x80000000ULL)));
  expect_fail("add rax, int64 min",
              x86_inst2(X86_ADD, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_imm((-9223372036854775807LL - 1))));
  expect_fail("test rax, 0xffffffff",
              x86_inst2(X86_TEST, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_uimm(0xFFFFFFFFULL)));
  expect_fail("mov al, 200 signed",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_8),
                        x86_imm(200)));
  expect_fail("mov al, 256",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_8),
                        x86_uimm(256)));
  expect_fail("mov ax, 0x10000",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_16),
                        x86_uimm(0x10000)));
  expect_fail("mov eax, 0x100000000",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(0x100000000ULL)));
  expect_fail("imul rax, rcx, 0x80000000",
              x86_inst3(X86_IMUL, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64),
                        x86_uimm(0x80000000ULL)));
  expect_fail("shl eax, 256",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_uimm(256)));
  expect_fail("shl eax, -1",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_imm(-1)));
  expect_fail("shl eax, dl",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_RDX, X86_WIDTH_8)));
  expect_fail("shl eax, rcx64",
              x86_inst2(X86_SHL, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_RCX, X86_WIDTH_64)));
  expect_fail("push 0x80000000",
              x86_inst1(X86_PUSH, x86_uimm(0x80000000ULL)));
  expect_fail("ret 0x10000", x86_inst1(X86_RET, x86_uimm(0x10000)));
  expect_fail("index rsp",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RAX, X86_REG_RSP, 2,
                                0)));
  expect_fail("scale 3",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RAX, X86_REG_RBX, 3,
                                0)));
  expect_fail("index with scale 0",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_RAX, X86_REG_RBX, 0,
                                0)));
  expect_fail("xmm base",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_mem(X86_WIDTH_64, X86_REG_XMM0, X86_REG_NONE, 0,
                                0)));
  expect_fail("invalid width",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, (X86Width)24),
                        x86_reg(X86_REG_RBX, (X86Width)24)));
  expect_fail("movzx ax, bx",
              x86_inst2(X86_MOVZX, x86_reg(X86_REG_RAX, X86_WIDTH_16),
                        x86_reg(X86_REG_RBX, X86_WIDTH_16)));
  expect_fail("movsx eax, ebx",
              x86_inst2(X86_MOVSX, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_RBX, X86_WIDTH_32)));
  expect_fail("add imm, imm",
              x86_inst2(X86_ADD, x86_imm(1), x86_imm(2)));
  expect_fail("add mem, mem",
              x86_inst2(X86_ADD,
                        x86_mem_base(X86_WIDTH_64, X86_REG_RAX, 0),
                        x86_mem_base(X86_WIDTH_64, X86_REG_RBX, 0)));
  expect_fail("jcc bad cc",
              x86_inst_cc(X86_JCC, (X86CC)16, x86_label("x")));
  expect_fail("setcc 32-bit",
              x86_inst_cc(X86_SETCC, X86_CC_E,
                          x86_reg(X86_REG_RAX, X86_WIDTH_32)));
  expect_fail("jmp immediate", x86_inst1(X86_JMP, x86_imm(5)));
  expect_fail("call eax", x86_inst1(X86_CALL, x86_reg(X86_REG_RAX, X86_WIDTH_32)));
  expect_fail("movss width mismatch",
              x86_inst2(X86_MOVSS, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_64)));
  expect_fail("addss gpr dst",
              x86_inst2(X86_ADDSS, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)));
  expect_fail("cvtsi2ss xmm src",
              x86_inst2(X86_CVTSI2SS, x86_reg(X86_REG_XMM0, X86_WIDTH_32),
                        x86_reg(X86_REG_XMM1, X86_WIDTH_32)));
  expect_fail("ucomisd mem32",
              x86_inst2(X86_UCOMISD, x86_reg(X86_REG_XMM0, X86_WIDTH_64),
                        x86_mem_base(X86_WIDTH_32, X86_REG_RAX, 0)));
  expect_fail("mov r32, symbol",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_32),
                        x86_symbol("sym", 0)));
  expect_fail("mov r64, empty symbol",
              x86_inst2(X86_MOV, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_symbol("", 0)));
  expect_fail("lea reg source",
              x86_inst2(X86_LEA, x86_reg(X86_REG_RAX, X86_WIDTH_64),
                        x86_reg(X86_REG_RBX, X86_WIDTH_64)));

  {
    X86Encoder *enc = x86_encoder_new();
    assert(enc != NULL);
    assert(x86_label_define(enc, "") == -1);
    x86_encoder_free(enc);
  }
  {
    X86Encoder *enc = x86_encoder_new();
    assert(enc != NULL);
    assert(x86_emit(enc, &(X86Inst){.op = X86_CDQ}) == 0);
    assert(x86_encoder_code_size(enc) == 1);
    assert(x86_emit(enc, &(X86Inst){
                              .op = X86_ADD,
                              .dst = x86_reg(X86_REG_RAX, X86_WIDTH_64),
                              .src = x86_uimm(0x80000000ULL)}) == -1);
    assert(x86_encoder_code_size(enc) == 1);
    assert(strstr(x86_encoder_error(enc), "immediate") != NULL);
    assert(x86_emit(enc, &(X86Inst){.op = X86_RET}) == -1);
    assert(x86_encoder_finish(enc) == -1);
    x86_encoder_free(enc);
  }
}

int main(void) {
  test_mov();
  test_addressing();
  test_alu();
  test_imul_div_shift();
  test_inc_dec_nop_leave();
  test_extend_lea_xchg_stack();
  test_sse();
  test_fences_and_timestamps();
  test_setcc_and_labels();
  test_relocations();
  test_tls_addressing();
  test_errors();
  printf("x86 encoder tests passed\n");
  return 0;
}
