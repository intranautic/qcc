#include "qcc/x86_asm.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/x86.h"
#include "qcc/x86_encode.h"

#define ASM_ALIGN 16u
#define ASM_ERROR_SIZE 512

static char asm_error_text[ASM_ERROR_SIZE];

typedef struct {
  char *name;
  size_t offset;
} LocalLabel;

typedef struct {
  size_t offset;
  X86RelocEncoding kind;
  char *symbol; /* NULL for a local absolute reference resolved to .text */
  int64_t addend;
  int line;
  int section_target;
} AsmReloc;

typedef struct {
  const char *name;
  uint8_t *code;
  size_t code_len;
  size_t code_cap;
  LocalLabel *labels;
  size_t nlabels;
  size_t label_cap;
  AsmReloc *relocs;
  size_t nrelocs;
  size_t reloc_cap;
  int global;
  X86SymbolId sym_id;
  uint64_t text_offset;
} Helper;

typedef enum {
  OPER_NONE,
  OPER_REG,
  OPER_IMM,
  OPER_MEM,
  OPER_RIP,
  OPER_SYMBOL
} OperKind;

typedef struct {
  OperKind kind;
  X86Reg reg;
  X86Width reg_width;
  int is_xmm;
  int indirect;
  uint64_t imm;
  int negative;
  X86Reg base;
  X86Reg index;
  uint8_t scale;
  int32_t disp;
  char *sym;
  int32_t addend;
} Oper;

typedef enum {
  MN_NONE,
  MN_MOV,
  MN_MOVZX,
  MN_MOVSX,
  MN_LEA,
  MN_ALU,
  MN_TEST,
  MN_IMUL,
  MN_GROUP3,
  MN_INCDEC,
  MN_SHIFT,
  MN_XCHG,
  MN_PUSH,
  MN_POP,
  MN_RET,
  MN_CQO,
  MN_CDQ,
  MN_NOP,
  MN_LEAVE,
  MN_JCC,
  MN_JMP,
  MN_CALL,
  MN_SETCC,
  MN_SSE
} MnKind;

typedef struct {
  MnKind kind;
  X86Opcode op;
  X86CC cc;
  X86Width width;
  X86Width src_width;
  X86Width dst_width;
  int incdec_ext;
} MnInfo;

typedef struct {
  uint64_t magnitude;
  int negative;
} ParsedInt;

static void asm_set_error(const char *fmt, ...) {
  va_list ap;

  if (asm_error_text[0] != '\0')
    return;
  va_start(ap, fmt);
  vsnprintf(asm_error_text, sizeof asm_error_text, fmt, ap);
  va_end(ap);
  asm_error_text[sizeof asm_error_text - 1] = '\0';
}

static void asm_fail(const Helper *h, int line, const char *fmt, ...) {
  char detail[320];
  va_list ap;

  if (asm_error_text[0] != '\0')
    return;
  va_start(ap, fmt);
  vsnprintf(detail, sizeof detail, fmt, ap);
  va_end(ap);
  detail[sizeof detail - 1] = '\0';
  asm_set_error("inline asm helper '%s' line %d: %s",
                h && h->name ? h->name : "<unnamed>", line, detail);
}

static int name_eq(const char *a, const char *b) {
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
      return 0;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static char *dup_slice(const char *s, size_t n) {
  char *copy = malloc(n + 1);
  if (!copy)
    return NULL;
  memcpy(copy, s, n);
  copy[n] = '\0';
  return copy;
}

static char *trim_dup(const char *s, size_t n) {
  size_t start = 0;
  size_t end = n;
  while (start < end && isspace((unsigned char)s[start]))
    start++;
  while (end > start && isspace((unsigned char)s[end - 1]))
    end--;
  return dup_slice(s + start, end - start);
}

static char *trim_inplace(char *s) {
  char *start = s;
  char *end;
  while (*start && isspace((unsigned char)*start))
    start++;
  end = start + strlen(start);
  while (end > start && isspace((unsigned char)end[-1]))
    end--;
  *end = '\0';
  return start;
}

static int parse_integer(const char *text, ParsedInt *out) {
  const char *s = text;
  int neg = 0;
  int base = 10;
  uint64_t value = 0;

  while (*s && isspace((unsigned char)*s))
    s++;
  if (*s == '-') {
    neg = 1;
    s++;
  } else if (*s == '+') {
    s++;
  }
  if (*s == '\0')
    return -1;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s += 2;
  } else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
    base = 2;
    s += 2;
  } else if (s[0] == '0') {
    base = 8;
  }
  if (*s == '\0')
    return -1;
  for (; *s; s++) {
    int digit;
    if (*s >= '0' && *s <= '9')
      digit = *s - '0';
    else if (*s >= 'a' && *s <= 'f')
      digit = *s - 'a' + 10;
    else if (*s >= 'A' && *s <= 'F')
      digit = *s - 'A' + 10;
    else
      return -1;
    if (digit >= base)
      return -1;
    if (value > (UINT64_MAX - (uint64_t)digit) / (uint64_t)base)
      return -1;
    value = value * (uint64_t)base + (uint64_t)digit;
  }
  if (neg && value > ((uint64_t)1 << 63))
    return -1;
  out->magnitude = value;
  out->negative = neg;
  return 0;
}

static int looks_integer(const char *s) {
  while (*s && isspace((unsigned char)*s))
    s++;
  if (*s == '+' || *s == '-')
    s++;
  return isdigit((unsigned char)*s) != 0;
}

static int parsed_to_i32(const ParsedInt *p, int32_t *out) {
  if (p->negative) {
    if (p->magnitude > ((uint64_t)1 << 31))
      return -1;
    if (p->magnitude == ((uint64_t)1 << 31))
      *out = INT32_MIN;
    else
      *out = (int32_t)(-(int64_t)p->magnitude);
  } else {
    if (p->magnitude > (uint64_t)INT32_MAX)
      return -1;
    *out = (int32_t)p->magnitude;
  }
  return 0;
}

static int parse_i32(const char *text, int32_t *out) {
  ParsedInt p;
  if (parse_integer(text, &p) != 0)
    return -1;
  return parsed_to_i32(&p, out);
}

static int is_sym_start(char c) {
  return isalpha((unsigned char)c) || c == '_' || c == '.';
}

static int is_sym_char(char c) {
  return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '$';
}

static int valid_symbol_name(const char *s) {
  const char *p = s;
  if (!s || !*s || !is_sym_start(*s))
    return 0;
  for (p++; *p; p++) {
    if (!is_sym_char(*p))
      return 0;
  }
  return 1;
}

static int parse_register_name(const char *tok, X86Reg *out_reg,
                               X86Width *out_width, int *out_xmm) {
  static const char *const gpr64[8] = {"rax", "rcx", "rdx", "rbx",
                                       "rsp", "rbp", "rsi", "rdi"};
  static const char *const gpr32[8] = {"eax", "ecx", "edx", "ebx",
                                       "esp", "ebp", "esi", "edi"};
  static const char *const gpr16[8] = {"ax", "cx", "dx", "bx",
                                       "sp", "bp", "si", "di"};
  static const char *const gpr8[8] = {"al", "cl", "dl", "bl",
                                      "spl", "bpl", "sil", "dil"};
  const char *name;
  int i;

  if (!tok || tok[0] != '%' || tok[1] == '\0')
    return -1;
  name = tok + 1;
  if (name_eq(name, "rip"))
    return -1;
  if (name_eq(name, "ah") || name_eq(name, "ch") || name_eq(name, "dh") ||
      name_eq(name, "bh"))
    return -2;

  if (strlen(name) >= 4 && tolower((unsigned char)name[0]) == 'x' &&
      tolower((unsigned char)name[1]) == 'm' &&
      tolower((unsigned char)name[2]) == 'm') {
    const char *p = name + 3;
    unsigned n = 0;
    while (*p) {
      if (!isdigit((unsigned char)*p))
        return -1;
      n = n * 10u + (unsigned)(*p - '0');
      if (n > 15)
        return -1;
      p++;
    }
    *out_reg = (X86Reg)((int)X86_REG_XMM0 + (int)n);
    *out_width = X86_WIDTH_32;
    *out_xmm = 1;
    return 0;
  }

  for (i = 0; i < 8; i++) {
    if (name_eq(name, gpr64[i])) {
      *out_reg = (X86Reg)i;
      *out_width = X86_WIDTH_64;
      *out_xmm = 0;
      return 0;
    }
  }
  for (i = 0; i < 8; i++) {
    if (name_eq(name, gpr32[i])) {
      *out_reg = (X86Reg)i;
      *out_width = X86_WIDTH_32;
      *out_xmm = 0;
      return 0;
    }
  }
  for (i = 0; i < 8; i++) {
    if (name_eq(name, gpr16[i])) {
      *out_reg = (X86Reg)i;
      *out_width = X86_WIDTH_16;
      *out_xmm = 0;
      return 0;
    }
  }
  for (i = 0; i < 8; i++) {
    if (name_eq(name, gpr8[i])) {
      *out_reg = (X86Reg)i;
      *out_width = X86_WIDTH_8;
      *out_xmm = 0;
      return 0;
    }
  }

  if ((name[0] == 'r' || name[0] == 'R') && isdigit((unsigned char)name[1])) {
    const char *p = name + 1;
    unsigned n = 0;
    int digits = 0;
    while (*p && isdigit((unsigned char)*p)) {
      n = n * 10u + (unsigned)(*p - '0');
      if (n > 15)
        return -1;
      p++;
      digits++;
    }
    if (digits == 0 || n < 8)
      return -1;
    if (*p == '\0') {
      *out_width = X86_WIDTH_64;
    } else if (p[1] == '\0' && (tolower((unsigned char)*p) == 'd')) {
      *out_width = X86_WIDTH_32;
    } else if (p[1] == '\0' && (tolower((unsigned char)*p) == 'w')) {
      *out_width = X86_WIDTH_16;
    } else if (p[1] == '\0' && (tolower((unsigned char)*p) == 'b')) {
      *out_width = X86_WIDTH_8;
    } else {
      return -1;
    }
    *out_reg = (X86Reg)((int)X86_REG_R8 + (int)(n - 8u));
    *out_xmm = 0;
    return 0;
  }
  return -1;
}

static int parse_symbol_expr(const char *text, Oper *out, Helper *h,
                             int line) {
  const char *s = text;
  const char *start;
  const char *p;
  char *name;
  int32_t addend = 0;

  while (*s && isspace((unsigned char)*s))
    s++;
  if (!is_sym_start(*s)) {
    asm_fail(h, line, "invalid symbol '%s'", text);
    return -1;
  }
  start = s;
  p = s + 1;
  while (*p && is_sym_char(*p))
    p++;
  name = dup_slice(start, (size_t)(p - start));
  if (!name) {
    asm_fail(h, line, "out of memory");
    return -1;
  }
  while (*p && isspace((unsigned char)*p))
    p++;
  if (*p != '\0') {
    ParsedInt pi;
    if (*p != '+' && *p != '-') {
      free(name);
      asm_fail(h, line, "invalid symbol expression '%s'", text);
      return -1;
    }
    if (parse_integer(p, &pi) != 0 || parsed_to_i32(&pi, &addend) != 0) {
      free(name);
      asm_fail(h, line, "invalid symbol addend '%s'", text);
      return -1;
    }
  }
  out->sym = name;
  out->addend = addend;
  return 0;
}

static int parse_address_reg(const char *part, X86Reg *out, Helper *h,
                             int line) {
  X86Reg reg;
  X86Width width;
  int xmm;
  int rc;

  if (*part == '\0') {
    *out = X86_REG_NONE;
    return 0;
  }
  if (part[0] != '%') {
    asm_fail(h, line, "invalid memory register '%s'", part);
    return -1;
  }
  rc = parse_register_name(part, &reg, &width, &xmm);
  if (rc == -2) {
    asm_fail(h, line, "high-byte registers are not supported");
    return -1;
  }
  if (rc != 0 || xmm ||
      (width != X86_WIDTH_32 && width != X86_WIDTH_64)) {
    asm_fail(h, line, "memory address register must be a GPR");
    return -1;
  }
  *out = reg;
  return 0;
}

static int parse_operand(const char *text, Oper *out, Helper *h, int line) {
  char *w;
  char *p;

  memset(out, 0, sizeof *out);
  out->base = X86_REG_NONE;
  out->index = X86_REG_NONE;
  out->reg = X86_REG_NONE;
  w = trim_dup(text, strlen(text));
  if (!w) {
    asm_fail(h, line, "out of memory");
    return -1;
  }
  p = w;
  if (*p == '*') {
    char *rest;
    out->indirect = 1;
    p++;
    while (*p && isspace((unsigned char)*p))
      p++;
    rest = trim_dup(p, strlen(p));
    free(w);
    if (!rest) {
      asm_fail(h, line, "out of memory");
      return -1;
    }
    w = rest;
    p = w;
  }
  if (*p == '\0') {
    free(w);
    asm_fail(h, line, "empty operand");
    return -1;
  }

  if (*p == '%') {
    int rc = parse_register_name(p, &out->reg, &out->reg_width,
                                 &out->is_xmm);
    if (rc == -2) {
      free(w);
      asm_fail(h, line, "high-byte registers are not supported");
      return -1;
    }
    if (rc != 0) {
      /* Format while p still points into w; asm_fail copies the text. */
      asm_fail(h, line, "invalid register '%s'", p);
      free(w);
      return -1;
    }
    out->kind = OPER_REG;
    free(w);
    return 0;
  }

  if (*p == '$') {
    char *r = p + 1;
    while (*r && isspace((unsigned char)*r))
      r++;
    if (looks_integer(r)) {
      ParsedInt pi;
      if (parse_integer(r, &pi) != 0) {
        asm_fail(h, line, "invalid immediate '%s'", p);
        free(w);
        return -1;
      }
      out->kind = OPER_IMM;
      out->imm = pi.magnitude;
      out->negative = pi.negative;
      free(w);
      return 0;
    }
    if (parse_symbol_expr(r, out, h, line) != 0) {
      free(w);
      return -1;
    }
    out->kind = OPER_SYMBOL;
    free(w);
    return 0;
  }

  {
    char *open = strchr(p, '(');
    if (!open) {
      if (looks_integer(p)) {
        free(w);
        asm_fail(h, line, "bare numeric memory operands are not supported");
        return -1;
      }
      if (strchr(p, ')')) {
        free(w);
        asm_fail(h, line, "unmatched ')' in operand");
        return -1;
      }
      if (parse_symbol_expr(p, out, h, line) != 0) {
        free(w);
        return -1;
      }
      out->kind = OPER_SYMBOL;
      free(w);
      return 0;
    } else {
      char *close = strchr(open, ')');
      char *pre;
      char *inside;
      char *after;
      if (!close || strchr(close + 1, ')') || strchr(open + 1, '(') ||
          (open == p && p[0] == '(' && p[1] == ')')) {
        free(w);
        asm_fail(h, line, "invalid memory operand '%s'", text);
        return -1;
      }
      after = close + 1;
      while (*after && isspace((unsigned char)*after))
        after++;
      if (*after != '\0') {
        free(w);
        asm_fail(h, line, "invalid characters after ')' in operand '%s'",
                 text);
        return -1;
      }
      *open = '\0';
      pre = trim_inplace(p);
      *close = '\0';
      inside = trim_inplace(open + 1);

      if (name_eq(inside, "%rip")) {
        if (*pre == '\0') {
          free(w);
          asm_fail(h, line, "missing symbol before (%%rip)");
          return -1;
        }
        if (parse_symbol_expr(pre, out, h, line) != 0) {
          free(w);
          return -1;
        }
        out->kind = OPER_RIP;
        free(w);
        return 0;
      } else {
        char *parts[4];
        int nparts = 0;
        char *q = inside;
        int32_t disp = 0;
        X86Reg base = X86_REG_NONE;
        X86Reg index = X86_REG_NONE;
        uint8_t scale = 0;

        if (*inside == '\0') {
          free(w);
          asm_fail(h, line, "empty memory address");
          return -1;
        }
        for (;;) {
          char *comma = strchr(q, ',');
          if (nparts >= 3) {
            free(w);
            asm_fail(h, line, "too many components in memory operand");
            return -1;
          }
          if (comma)
            *comma = '\0';
          parts[nparts++] = trim_inplace(q);
          if (!comma)
            break;
          q = comma + 1;
        }
        if (nparts < 1 || nparts > 3) {
          free(w);
          asm_fail(h, line, "invalid memory operand '%s'", text);
          return -1;
        }
        if (parse_address_reg(parts[0], &base, h, line) != 0) {
          free(w);
          return -1;
        }
        if (nparts >= 2) {
          if (parse_address_reg(parts[1], &index, h, line) != 0) {
            free(w);
            return -1;
          }
        }
        if (nparts == 3) {
          ParsedInt pi;
          if (parse_integer(parts[2], &pi) != 0 || pi.negative ||
              pi.magnitude == 0 ||
              (pi.magnitude != 1 && pi.magnitude != 2 &&
               pi.magnitude != 4 && pi.magnitude != 8)) {
            asm_fail(h, line, "invalid memory scale '%s'", parts[2]);
            free(w);
            return -1;
          }
          scale = (uint8_t)pi.magnitude;
        } else if (index != X86_REG_NONE) {
          scale = 1;
        }
        if (index == X86_REG_NONE && scale > 1) {
          free(w);
          asm_fail(h, line, "memory scale requires an index register");
          return -1;
        }
        if (base == X86_REG_NONE && index == X86_REG_NONE) {
          free(w);
          asm_fail(h, line, "memory operand has no base or index register");
          return -1;
        }
        if (*pre != '\0') {
          if (parse_i32(pre, &disp) != 0) {
            asm_fail(h, line, "invalid memory displacement '%s'", pre);
            free(w);
            return -1;
          }
        }
        out->kind = OPER_MEM;
        out->base = base;
        out->index = index;
        out->scale = scale;
        out->disp = disp;
        free(w);
        return 0;
      }
    }
  }
}

static void free_operand(Oper *op) {
  if (op && op->sym) {
    free(op->sym);
    op->sym = NULL;
  }
}

static int parse_operands(char *rest, Oper *ops, int *out_count, Helper *h,
                          int line) {
  char *p = rest;
  char *start;
  int depth = 0;
  int count = 0;

  if (!rest || *trim_inplace(rest) == '\0') {
    *out_count = 0;
    return 0;
  }
  start = rest;
  for (;;) {
    char c = *p;
    if (c == '(') {
      depth++;
    } else if (c == ')') {
      depth--;
      if (depth < 0) {
        while (count > 0)
          free_operand(&ops[--count]);
        asm_fail(h, line, "unmatched ')' in operand list");
        return -1;
      }
    } else if ((c == ',' && depth == 0) || c == '\0') {
      char saved = c;
      *p = '\0';
      if (count >= 3) {
        while (count > 0)
          free_operand(&ops[--count]);
        asm_fail(h, line, "too many operands");
        return -1;
      }
      if (parse_operand(start, &ops[count], h, line) != 0) {
        while (count > 0)
          free_operand(&ops[--count]);
        return -1;
      }
      count++;
      if (saved == '\0')
        break;
      start = p + 1;
    }
    p++;
  }
  if (depth != 0) {
    while (count > 0)
      free_operand(&ops[--count]);
    asm_fail(h, line, "unmatched '(' in operand list");
    return -1;
  }
  *out_count = count;
  return 0;
}

static int helper_reserve_code(Helper *h, size_t extra) {
  size_t need, cap;
  uint8_t *p;
  if (extra > SIZE_MAX - h->code_len) {
    asm_set_error("inline asm helper '%s': code size overflow", h->name);
    return -1;
  }
  need = h->code_len + extra;
  if (need <= h->code_cap)
    return 0;
  cap = h->code_cap ? h->code_cap : 64;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  p = realloc(h->code, cap);
  if (!p) {
    asm_set_error("inline asm helper '%s': out of memory", h->name);
    return -1;
  }
  h->code = p;
  h->code_cap = cap;
  return 0;
}

static int helper_emit_bytes(Helper *h, const uint8_t *bytes, size_t n,
                             int line) {
  if (n == 0)
    return 0;
  if (helper_reserve_code(h, n) != 0)
    return -1;
  memcpy(h->code + h->code_len, bytes, n);
  h->code_len += n;
  (void)line;
  return 0;
}

static int find_label(const Helper *h, const char *name) {
  size_t i;
  for (i = 0; i < h->nlabels; i++) {
    if (strcmp(h->labels[i].name, name) == 0)
      return (int)i;
  }
  return -1;
}

static int add_label(Helper *h, const char *name, size_t offset, int line) {
  LocalLabel *labels;
  size_t cap;
  char *copy;

  if (find_label(h, name) >= 0) {
    asm_fail(h, line, "duplicate label '%s'", name);
    return -1;
  }
  copy = strdup(name);
  if (!copy) {
    asm_fail(h, line, "out of memory");
    return -1;
  }
  if (h->nlabels == h->label_cap) {
    cap = h->label_cap ? h->label_cap * 2 : 8;
    labels = realloc(h->labels, cap * sizeof *labels);
    if (!labels) {
      free(copy);
      asm_fail(h, line, "out of memory");
      return -1;
    }
    h->labels = labels;
    h->label_cap = cap;
  }
  h->labels[h->nlabels].name = copy;
  h->labels[h->nlabels].offset = offset;
  h->nlabels++;
  return 0;
}

static int helper_add_reloc(Helper *h, size_t offset, X86RelocEncoding kind,
                            const char *symbol, int64_t addend, int line) {
  AsmReloc *relocs;
  size_t cap;
  char *copy = NULL;

  if (symbol) {
    copy = strdup(symbol);
    if (!copy) {
      asm_fail(h, line, "out of memory");
      return -1;
    }
  }
  if (h->nrelocs == h->reloc_cap) {
    cap = h->reloc_cap ? h->reloc_cap * 2 : 8;
    relocs = realloc(h->relocs, cap * sizeof *relocs);
    if (!relocs) {
      free(copy);
      asm_fail(h, line, "out of memory");
      return -1;
    }
    h->relocs = relocs;
    h->reloc_cap = cap;
  }
  h->relocs[h->nrelocs].offset = offset;
  h->relocs[h->nrelocs].kind = kind;
  h->relocs[h->nrelocs].symbol = copy;
  h->relocs[h->nrelocs].addend = addend;
  h->relocs[h->nrelocs].line = line;
  h->relocs[h->nrelocs].section_target = 0;
  h->nrelocs++;
  return 0;
}

static X86Encoder *emit_encoder_begin(Helper *h, int line) {
  X86Encoder *enc = x86_encoder_new();
  if (enc == NULL)
    asm_fail(h, line, "out of memory creating encoder");
  return enc;
}

static int emit_encoder_fail(Helper *h, X86Encoder *enc, int line) {
  const char *msg = x86_encoder_error(enc);
  asm_fail(h, line, "%s", msg && *msg ? msg : "invalid instruction operands");
  x86_encoder_free(enc);
  return -1;
}

static int emit_encoder_run(Helper *h, X86Encoder *enc, int line) {
  const uint8_t *code;
  size_t code_len;
  size_t reloc_count;
  size_t r;
  size_t base;

  if (x86_encoder_finish(enc) != 0) {
    const char *msg = x86_encoder_error(enc);
    asm_fail(h, line, "encoder: %s", msg && *msg ? msg : "encoding failed");
    x86_encoder_free(enc);
    return -1;
  }
  code = x86_encoder_code(enc);
  code_len = x86_encoder_code_size(enc);
  base = h->code_len;
  if (helper_emit_bytes(h, code, code_len, line) != 0) {
    x86_encoder_free(enc);
    return -1;
  }
  reloc_count = x86_encoder_reloc_count(enc);
  for (r = 0; r < reloc_count; r++) {
    const X86Reloc *rel = x86_encoder_reloc(enc, r);
    if (!rel) {
      x86_encoder_free(enc);
      asm_fail(h, line, "internal error: missing encoder relocation");
      return -1;
    }
    if (helper_add_reloc(h, base + rel->offset, rel->kind, rel->symbol,
                         rel->addend, line) != 0) {
      x86_encoder_free(enc);
      return -1;
    }
  }
  x86_encoder_free(enc);
  return 0;
}

static int emit_encoder_inst(Helper *h, const X86Inst *inst, int line) {
  X86Encoder *enc = emit_encoder_begin(h, line);

  if (enc == NULL) return -1;
  if (x86_emit(enc, inst) != 0)
    return emit_encoder_fail(h, enc, line);
  return emit_encoder_run(h, enc, line);
}

static int emit_encoder_nop(Helper *h, int line) {
  X86Encoder *enc = emit_encoder_begin(h, line);

  if (enc == NULL) return -1;
  if (x86_emit_nop(enc) != 0)
    return emit_encoder_fail(h, enc, line);
  return emit_encoder_run(h, enc, line);
}

static int emit_encoder_leave(Helper *h, int line) {
  X86Encoder *enc = emit_encoder_begin(h, line);

  if (enc == NULL) return -1;
  if (x86_emit_leave(enc) != 0)
    return emit_encoder_fail(h, enc, line);
  return emit_encoder_run(h, enc, line);
}

static int emit_inc_dec(Helper *h, const Oper *op, X86Width width, int ext,
                        int line) {
  X86Op xop;
  X86Encoder *enc;

  if (op->kind != OPER_REG && op->kind != OPER_MEM && op->kind != OPER_RIP) {
    asm_fail(h, line, "inc/dec requires a register or memory operand");
    return -1;
  }
  if (op->kind == OPER_REG) {
    if (op->is_xmm || op->reg_width != width) {
      asm_fail(h, line, "inc/dec operand width mismatch");
      return -1;
    }
    xop = x86_reg(op->reg, op->reg_width);
  } else if (op->kind == OPER_MEM) {
    xop = x86_mem(width, op->base, op->index, op->scale, op->disp);
  } else {
    xop = x86_rip_sym(width, op->sym, op->addend);
  }
  enc = emit_encoder_begin(h, line);
  if (enc == NULL) return -1;
  if (x86_emit_inc_dec(enc, xop, ext) != 0)
    return emit_encoder_fail(h, enc, line);
  return emit_encoder_run(h, enc, line);
}

static X86Width width_from_suffix(char c, int *ok) {
  *ok = 1;
  switch (c) {
  case 'b': return X86_WIDTH_8;
  case 'w': return X86_WIDTH_16;
  case 'l': return X86_WIDTH_32;
  case 'q': return X86_WIDTH_64;
  default: *ok = 0; return X86_WIDTH_64;
  }
}

static const struct {
  const char *name;
  X86CC cc;
} cc_names[] = {
    {"o", X86_CC_O},   {"no", X86_CC_NO}, {"b", X86_CC_B},
    {"c", X86_CC_B},   {"nae", X86_CC_B}, {"ae", X86_CC_AE},
    {"nb", X86_CC_AE}, {"nc", X86_CC_AE}, {"e", X86_CC_E},
    {"z", X86_CC_E},   {"ne", X86_CC_NE}, {"nz", X86_CC_NE},
    {"be", X86_CC_BE}, {"na", X86_CC_BE}, {"a", X86_CC_A},
    {"nbe", X86_CC_A}, {"s", X86_CC_S},   {"ns", X86_CC_NS},
    {"p", X86_CC_P},   {"pe", X86_CC_P},  {"np", X86_CC_NP},
    {"po", X86_CC_NP}, {"l", X86_CC_L},   {"nge", X86_CC_L},
    {"ge", X86_CC_GE}, {"nl", X86_CC_GE}, {"le", X86_CC_LE},
    {"ng", X86_CC_LE}, {"g", X86_CC_G},   {"nle", X86_CC_G},
};

static int parse_cc_name(const char *name, X86CC *out) {
  size_t i;
  for (i = 0; i < sizeof cc_names / sizeof cc_names[0]; i++) {
    if (name_eq(name, cc_names[i].name)) {
      *out = cc_names[i].cc;
      return 0;
    }
  }
  return -1;
}

static int parse_movx_mnemonic(const char *mnem, MnInfo *info) {
  size_t len = strlen(mnem);
  int sign;
  int ok;
  X86Width sw, dw;

  if (len != 6)
    return 0;
  if (strncmp(mnem, "movz", 4) == 0)
    sign = 0;
  else if (strncmp(mnem, "movs", 4) == 0)
    sign = 1;
  else
    return 0;
  sw = 0;
  dw = 0;
  switch (mnem[4]) {
  case 'b': sw = X86_WIDTH_8; break;
  case 'w': sw = X86_WIDTH_16; break;
  case 'l': sw = X86_WIDTH_32; break;
  default: return 0;
  }
  switch (mnem[5]) {
  case 'w': dw = X86_WIDTH_16; break;
  case 'l': dw = X86_WIDTH_32; break;
  case 'q': dw = X86_WIDTH_64; break;
  default: return 0;
  }
  if (!sign) {
    if (sw == X86_WIDTH_32 || (int)dw <= (int)sw)
      return 0;
    info->kind = MN_MOVZX;
    info->op = X86_MOVZX;
    info->src_width = sw;
    info->dst_width = dw;
    info->width = 0;
    ok = 1;
    return ok ? 1 : 0;
  }
  if (sw == X86_WIDTH_32) {
    if (dw != X86_WIDTH_64)
      return 0;
  } else if ((int)dw <= (int)sw) {
    return 0;
  }
  info->kind = MN_MOVSX;
  info->op = X86_MOVSX;
  info->src_width = sw;
  info->dst_width = dw;
  info->width = 0;
  return 1;
}

static int parse_sse_mnemonic(const char *mnem, MnInfo *info) {
  static const struct {
    const char *name;
    X86Opcode op;
    X86Width width;
  } sse[] = {
      {"movss", X86_MOVSS, X86_WIDTH_32},
      {"movsd", X86_MOVSD, X86_WIDTH_64},
      {"addss", X86_ADDSS, X86_WIDTH_32},
      {"subss", X86_SUBSS, X86_WIDTH_32},
      {"mulss", X86_MULSS, X86_WIDTH_32},
      {"divss", X86_DIVSS, X86_WIDTH_32},
      {"addsd", X86_ADDSD, X86_WIDTH_64},
      {"subsd", X86_SUBSD, X86_WIDTH_64},
      {"mulsd", X86_MULSD, X86_WIDTH_64},
      {"divsd", X86_DIVSD, X86_WIDTH_64},
      {"ucomiss", X86_UCOMISS, X86_WIDTH_32},
      {"ucomisd", X86_UCOMISD, X86_WIDTH_64},
      {"xorps", X86_XORPS, X86_WIDTH_32},
      {"xorpd", X86_XORPD, X86_WIDTH_64},
  };
  size_t i;
  for (i = 0; i < sizeof sse / sizeof sse[0]; i++) {
    if (strcmp(mnem, sse[i].name) == 0) {
      info->kind = MN_SSE;
      info->op = sse[i].op;
      info->width = sse[i].width;
      return 0;
    }
  }
  return -1;
}

static int parse_mnemonic(const char *mnem, MnInfo *info) {
  static const struct {
    const char *base;
    MnKind kind;
    X86Opcode op;
    unsigned mask; /* q=1 l=2 w=4 b=8 */
    int allow_unsuffixed;
  } bases[] = {
      {"mov", MN_MOV, X86_MOV, 15, 1},
      {"lea", MN_LEA, X86_LEA, 7, 1},
      {"add", MN_ALU, X86_ADD, 15, 1},
      {"sub", MN_ALU, X86_SUB, 15, 1},
      {"and", MN_ALU, X86_AND, 15, 1},
      {"or", MN_ALU, X86_OR, 15, 1},
      {"xor", MN_ALU, X86_XOR, 15, 1},
      {"cmp", MN_ALU, X86_CMP, 15, 1},
      {"test", MN_TEST, X86_TEST, 15, 1},
      {"imul", MN_IMUL, X86_IMUL, 15, 1},
      {"neg", MN_GROUP3, X86_NEG, 15, 1},
      {"not", MN_GROUP3, X86_NOT, 15, 1},
      {"div", MN_GROUP3, X86_DIV, 15, 1},
      {"idiv", MN_GROUP3, X86_IDIV, 15, 1},
      {"shl", MN_SHIFT, X86_SHL, 15, 1},
      {"sal", MN_SHIFT, X86_SHL, 15, 1},
      {"shr", MN_SHIFT, X86_SHR, 15, 1},
      {"sar", MN_SHIFT, X86_SAR, 15, 1},
      {"xchg", MN_XCHG, X86_XCHG, 15, 1},
      {"push", MN_PUSH, X86_PUSH, 5, 1},
      {"pop", MN_POP, X86_POP, 5, 1},
      {"inc", MN_INCDEC, X86_ADD, 15, 1},
      {"dec", MN_INCDEC, X86_ADD, 15, 1},
      {"movabs", MN_MOV, X86_MOV, 1, 1},
  };
  size_t i;
  X86CC cc;

  memset(info, 0, sizeof *info);
  if (strcmp(mnem, "nop") == 0) {
    info->kind = MN_NOP;
    return 0;
  }
  if (strcmp(mnem, "leave") == 0 || strcmp(mnem, "leaveq") == 0) {
    info->kind = MN_LEAVE;
    return 0;
  }
  if (strcmp(mnem, "ret") == 0 || strcmp(mnem, "retq") == 0) {
    info->kind = MN_RET;
    info->op = X86_RET;
    return 0;
  }
  if (strcmp(mnem, "cqo") == 0 || strcmp(mnem, "cqto") == 0) {
    info->kind = MN_CQO;
    info->op = X86_CQO;
    return 0;
  }
  if (strcmp(mnem, "cdq") == 0 || strcmp(mnem, "cltd") == 0) {
    info->kind = MN_CDQ;
    info->op = X86_CDQ;
    return 0;
  }
  if (strcmp(mnem, "call") == 0 || strcmp(mnem, "callq") == 0) {
    info->kind = MN_CALL;
    info->op = X86_CALL;
    return 0;
  }
  if (strcmp(mnem, "jmp") == 0 || strcmp(mnem, "jmpq") == 0) {
    info->kind = MN_JMP;
    info->op = X86_JMP;
    return 0;
  }
  if (mnem[0] == 'j' && mnem[1] != '\0' &&
      parse_cc_name(mnem + 1, &cc) == 0) {
    info->kind = MN_JCC;
    info->op = X86_JCC;
    info->cc = cc;
    return 0;
  }
  if (strncmp(mnem, "set", 3) == 0 &&
      parse_cc_name(mnem + 3, &cc) == 0) {
    info->kind = MN_SETCC;
    info->op = X86_SETCC;
    info->cc = cc;
    info->width = X86_WIDTH_8;
    return 0;
  }
  if (parse_sse_mnemonic(mnem, info) == 0)
    return 0;
  if (parse_movx_mnemonic(mnem, info) == 1)
    return 0;

  for (i = 0; i < sizeof bases / sizeof bases[0]; i++) {
    size_t blen = strlen(bases[i].base);
    if (strcmp(mnem, bases[i].base) == 0) {
      if (!bases[i].allow_unsuffixed)
        break;
      info->kind = bases[i].kind;
      info->op = bases[i].op;
      info->width = 0;
      if (bases[i].kind == MN_INCDEC)
        info->incdec_ext = strcmp(mnem, "dec") == 0 ? 1 : 0;
      return 0;
    }
    if (strlen(mnem) == blen + 1 &&
        strncmp(mnem, bases[i].base, blen) == 0) {
      char suffix = mnem[blen];
      int ok = 0;
      X86Width w = width_from_suffix(suffix, &ok);
      unsigned bit = 0;
      if (!ok)
        continue;
      bit = suffix == 'q' ? 1u : suffix == 'l' ? 2u :
            suffix == 'w' ? 4u : 8u;
      if ((bases[i].mask & bit) == 0)
        continue;
      info->kind = bases[i].kind;
      info->op = bases[i].op;
      info->width = w;
      if (bases[i].kind == MN_INCDEC)
        info->incdec_ext = strcmp(bases[i].base, "dec") == 0 ? 1 : 0;
      return 0;
    }
  }
  return -1;
}

static int resolve_width(const MnInfo *mi, const Oper *ops, int nops,
                         Helper *h, int line, const char *mnem,
                         X86Width *out) {
  int i;
  if (mi->width != 0) {
    *out = mi->width;
    return 0;
  }
  for (i = nops - 1; i >= 0; i--) {
    if (ops[i].kind == OPER_REG && !ops[i].is_xmm) {
      if (mi->kind == MN_SHIFT && ops[i].reg == X86_REG_RCX &&
          ops[i].reg_width == X86_WIDTH_8)
        continue;
      *out = ops[i].reg_width;
      return 0;
    }
  }
  if (mi->kind == MN_PUSH || mi->kind == MN_POP) {
    *out = X86_WIDTH_64;
    return 0;
  }
  asm_fail(h, line, "instruction '%s' requires an operand-size suffix", mnem);
  return -1;
}

static X86Op make_imm_op(const Oper *op) {
  if (op->negative) {
    int64_t v;
    if (op->imm == ((uint64_t)1 << 63))
      v = INT64_MIN;
    else
      v = -(int64_t)op->imm;
    return x86_imm(v);
  }
  return x86_uimm(op->imm);
}

static void oper_to_x86(const Oper *op, X86Width width, X86Op *out) {
  switch (op->kind) {
  case OPER_REG:
    *out = x86_reg(op->reg, op->is_xmm ? width : op->reg_width);
    break;
  case OPER_IMM:
    *out = make_imm_op(op);
    break;
  case OPER_MEM:
    *out = x86_mem(width, op->base, op->index, op->scale, op->disp);
    break;
  case OPER_RIP:
    *out = x86_rip_sym(width, op->sym, op->addend);
    break;
  case OPER_SYMBOL:
    *out = x86_symbol(op->sym, op->addend);
    break;
  default: {
    X86Op none;
    memset(&none, 0, sizeof none);
    *out = none;
    break;
  }
  }
}

static int dispatch_instruction(Helper *h, const MnInfo *mi, Oper *ops,
                                int nops, int line, const char *mnem) {
  X86Inst inst;
  X86Op dst, src, src2;
  X86Width w;
  int i;

  for (i = 0; i < nops; i++) {
    if (ops[i].indirect && mi->kind != MN_CALL && mi->kind != MN_JMP) {
      asm_fail(h, line, "'*' operand is only valid for call/jmp");
      return -1;
    }
  }

  switch (mi->kind) {
  case MN_NOP: {
    if (nops != 0) {
      asm_fail(h, line, "nop takes no operands");
      return -1;
    }
    return emit_encoder_nop(h, line);
  }
  case MN_LEAVE: {
    if (nops != 0) {
      asm_fail(h, line, "leave takes no operands");
      return -1;
    }
    return emit_encoder_leave(h, line);
  }
  case MN_CQO:
  case MN_CDQ:
    if (nops != 0) {
      asm_fail(h, line, "%s takes no operands", mnem);
      return -1;
    }
    inst = x86_inst0(mi->op);
    return emit_encoder_inst(h, &inst, line);
  case MN_RET:
    if (nops == 0) {
      inst = x86_inst0(X86_RET);
      return emit_encoder_inst(h, &inst, line);
    }
    if (nops == 1 && ops[0].kind == OPER_IMM) {
      dst = make_imm_op(&ops[0]);
      inst = x86_inst1(X86_RET, dst);
      return emit_encoder_inst(h, &inst, line);
    }
    asm_fail(h, line, "ret takes zero operands or an immediate");
    return -1;
  case MN_JCC:
    if (nops != 1 || ops[0].indirect || ops[0].kind != OPER_SYMBOL) {
      asm_fail(h, line, "%s requires a label or symbol target", mnem);
      return -1;
    }
    dst = x86_symbol(ops[0].sym, ops[0].addend);
    inst = x86_inst_cc(X86_JCC, mi->cc, dst);
    return emit_encoder_inst(h, &inst, line);
  case MN_JMP:
  case MN_CALL:
    if (nops != 1) {
      asm_fail(h, line, "%s takes one operand", mnem);
      return -1;
    }
    if (ops[0].kind == OPER_SYMBOL) {
      if (ops[0].indirect) {
        asm_fail(h, line, "indirect %s requires a register or memory operand",
                 mnem);
        return -1;
      }
      dst = x86_symbol(ops[0].sym, ops[0].addend);
      inst = x86_inst1(mi->op, dst);
      return emit_encoder_inst(h, &inst, line);
    }
    if (ops[0].kind == OPER_REG || ops[0].kind == OPER_MEM ||
        ops[0].kind == OPER_RIP) {
      if (ops[0].kind == OPER_REG) {
        if (ops[0].is_xmm || ops[0].reg_width != X86_WIDTH_64) {
          asm_fail(h, line, "indirect %s target must be a 64-bit GPR",
                   mnem);
          return -1;
        }
      }
      oper_to_x86(&ops[0], X86_WIDTH_64, &dst);
      inst = x86_inst1(mi->op, dst);
      return emit_encoder_inst(h, &inst, line);
    }
    asm_fail(h, line, "invalid %s target", mnem);
    return -1;
  case MN_SETCC:
    if (nops != 1 || ops[0].indirect) {
      asm_fail(h, line, "%s takes one operand", mnem);
      return -1;
    }
    if (ops[0].kind != OPER_REG && ops[0].kind != OPER_MEM &&
        ops[0].kind != OPER_RIP) {
      asm_fail(h, line, "%s destination must be register or memory", mnem);
      return -1;
    }
    if (ops[0].kind == OPER_REG &&
        (ops[0].is_xmm || ops[0].reg_width != X86_WIDTH_8)) {
      asm_fail(h, line, "%s destination must be an 8-bit GPR", mnem);
      return -1;
    }
    oper_to_x86(&ops[0], X86_WIDTH_8, &dst);
    inst = x86_inst_cc(X86_SETCC, mi->cc, dst);
    return emit_encoder_inst(h, &inst, line);
  case MN_MOVZX:
  case MN_MOVSX:
    if (nops != 2) {
      asm_fail(h, line, "%s takes two operands", mnem);
      return -1;
    }
    if (ops[1].kind != OPER_REG || ops[1].is_xmm ||
        ops[1].reg_width != mi->dst_width) {
      asm_fail(h, line, "%s destination must be a %d-bit GPR", mnem,
               (int)mi->dst_width);
      return -1;
    }
    if (ops[0].kind == OPER_REG) {
      if (ops[0].is_xmm || ops[0].reg_width != mi->src_width) {
        asm_fail(h, line, "%s source width mismatch", mnem);
        return -1;
      }
    } else if (ops[0].kind != OPER_MEM && ops[0].kind != OPER_RIP) {
      asm_fail(h, line, "%s source must be register or memory", mnem);
      return -1;
    }
    oper_to_x86(&ops[1], mi->dst_width, &dst);
    oper_to_x86(&ops[0], mi->src_width, &src);
    inst = x86_inst2(mi->op, dst, src);
    return emit_encoder_inst(h, &inst, line);
  case MN_LEA:
    if (nops != 2) {
      asm_fail(h, line, "lea takes two operands");
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind != OPER_MEM && ops[0].kind != OPER_RIP) {
      asm_fail(h, line, "lea source must be a memory operand");
      return -1;
    }
    oper_to_x86(&ops[1], w, &dst);
    oper_to_x86(&ops[0], w, &src);
    inst = x86_inst2(X86_LEA, dst, src);
    return emit_encoder_inst(h, &inst, line);
  case MN_MOV:
    if (nops != 2) {
      asm_fail(h, line, "mov takes two operands");
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind == OPER_SYMBOL && w != X86_WIDTH_64) {
      asm_fail(h, line, "symbolic mov requires a 64-bit operand");
      return -1;
    }
    if (ops[1].kind == OPER_SYMBOL) {
      asm_fail(h, line, "symbol cannot be a mov destination");
      return -1;
    }
    oper_to_x86(&ops[1], w, &dst);
    oper_to_x86(&ops[0], w, &src);
    inst = x86_inst2(X86_MOV, dst, src);
    return emit_encoder_inst(h, &inst, line);
  case MN_ALU:
  case MN_TEST:
  case MN_XCHG:
    if (nops != 2) {
      asm_fail(h, line, "%s takes two operands", mnem);
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind == OPER_SYMBOL || ops[1].kind == OPER_SYMBOL) {
      asm_fail(h, line, "%s does not accept a bare symbol operand", mnem);
      return -1;
    }
    oper_to_x86(&ops[1], w, &dst);
    oper_to_x86(&ops[0], w, &src);
    inst = x86_inst2(mi->op, dst, src);
    return emit_encoder_inst(h, &inst, line);
  case MN_IMUL:
    if (nops < 1 || nops > 3) {
      asm_fail(h, line, "imul takes one to three operands");
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    for (i = 0; i < nops; i++) {
      if (ops[i].kind == OPER_SYMBOL) {
        asm_fail(h, line, "imul does not accept a bare symbol operand");
        return -1;
      }
    }
    if (nops == 1) {
      oper_to_x86(&ops[0], w, &dst);
      inst = x86_inst1(X86_IMUL, dst);
    } else if (nops == 2) {
      oper_to_x86(&ops[1], w, &dst);
      oper_to_x86(&ops[0], w, &src);
      inst = x86_inst2(X86_IMUL, dst, src);
    } else {
      if (ops[0].kind != OPER_IMM) {
        asm_fail(h, line, "three-operand imul requires an immediate first");
        return -1;
      }
      oper_to_x86(&ops[2], w, &dst);
      oper_to_x86(&ops[1], w, &src);
      oper_to_x86(&ops[0], w, &src2);
      inst = x86_inst3(X86_IMUL, dst, src, src2);
    }
    return emit_encoder_inst(h, &inst, line);
  case MN_GROUP3:
    if (nops != 1) {
      asm_fail(h, line, "%s takes one operand", mnem);
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind == OPER_SYMBOL) {
      asm_fail(h, line, "%s does not accept a bare symbol operand", mnem);
      return -1;
    }
    oper_to_x86(&ops[0], w, &dst);
    inst = x86_inst1(mi->op, dst);
    return emit_encoder_inst(h, &inst, line);
  case MN_INCDEC:
    if (nops != 1) {
      asm_fail(h, line, "%s takes one operand", mnem);
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    return emit_inc_dec(h, &ops[0], w, mi->incdec_ext, line);
  case MN_SHIFT:
    if (nops != 2) {
      asm_fail(h, line, "%s takes two operands", mnem);
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind == OPER_SYMBOL || ops[1].kind == OPER_SYMBOL) {
      asm_fail(h, line, "%s does not accept a bare symbol operand", mnem);
      return -1;
    }
    oper_to_x86(&ops[1], w, &dst);
    oper_to_x86(&ops[0], w, &src);
    inst = x86_inst2(mi->op, dst, src);
    return emit_encoder_inst(h, &inst, line);
  case MN_PUSH:
  case MN_POP:
    if (nops != 1) {
      asm_fail(h, line, "%s takes one operand", mnem);
      return -1;
    }
    if (resolve_width(mi, ops, nops, h, line, mnem, &w) != 0)
      return -1;
    if (ops[0].kind == OPER_SYMBOL) {
      asm_fail(h, line, "%s does not accept a bare symbol operand", mnem);
      return -1;
    }
    oper_to_x86(&ops[0], w, &dst);
    inst = x86_inst1(mi->op, dst);
    return emit_encoder_inst(h, &inst, line);
  case MN_SSE:
    if (nops != 2) {
      asm_fail(h, line, "%s takes two operands", mnem);
      return -1;
    }
    w = mi->width;
    if (mi->op == X86_MOVSS || mi->op == X86_MOVSD) {
      if (ops[1].kind == OPER_REG && ops[1].is_xmm) {
        if (!((ops[0].kind == OPER_REG && ops[0].is_xmm) ||
              ops[0].kind == OPER_MEM || ops[0].kind == OPER_RIP)) {
          asm_fail(h, line, "%s source must be XMM or memory", mnem);
          return -1;
        }
      } else if (ops[1].kind == OPER_MEM || ops[1].kind == OPER_RIP) {
        if (!(ops[0].kind == OPER_REG && ops[0].is_xmm)) {
          asm_fail(h, line, "%s memory destination requires XMM source",
                   mnem);
          return -1;
        }
      } else {
        asm_fail(h, line, "invalid %s operands", mnem);
        return -1;
      }
    } else {
      if (!(ops[1].kind == OPER_REG && ops[1].is_xmm)) {
        asm_fail(h, line, "%s destination must be an XMM register", mnem);
        return -1;
      }
      if (!((ops[0].kind == OPER_REG && ops[0].is_xmm) ||
            ops[0].kind == OPER_MEM || ops[0].kind == OPER_RIP)) {
        asm_fail(h, line, "%s source must be XMM or memory", mnem);
        return -1;
      }
    }
    oper_to_x86(&ops[1], w, &dst);
    oper_to_x86(&ops[0], w, &src);
    inst = x86_inst2(mi->op, dst, src);
    return emit_encoder_inst(h, &inst, line);
  default:
    asm_fail(h, line, "unsupported instruction '%s'", mnem);
    return -1;
  }
}

static int process_instruction(Helper *h, char *text, int line) {
  char *p = text;
  char *mnem;
  char *rest;
  Oper ops[3];
  int nops = 0;
  int i;
  int rc;
  MnInfo mi;

  memset(ops, 0, sizeof ops);
  while (*p && isspace((unsigned char)*p))
    p++;
  mnem = p;
  while (*p && !isspace((unsigned char)*p))
    p++;
  if (*p)
    *p++ = '\0';
  while (*p && isspace((unsigned char)*p))
    p++;
  rest = p;
  if (*mnem == '\0') {
    asm_fail(h, line, "missing instruction");
    return -1;
  }
  for (p = mnem; *p; p++)
    *p = (char)tolower((unsigned char)*p);

  if (*rest != '\0') {
    if (parse_operands(rest, ops, &nops, h, line) != 0)
      return -1;
  }
  if (parse_mnemonic(mnem, &mi) != 0) {
    asm_fail(h, line, "unsupported instruction '%s'", mnem);
    for (i = 0; i < nops; i++)
      free_operand(&ops[i]);
    return -1;
  }
  rc = dispatch_instruction(h, &mi, ops, nops, line, mnem);
  for (i = 0; i < nops; i++)
    free_operand(&ops[i]);
  return rc;
}

static int process_directive(Helper *h, char *text, int line) {
  char *p = text;
  char *directive;
  char *rest;
  char *name;
  char *comma;
  char *type;

  directive = p;
  while (*p && !isspace((unsigned char)*p))
    p++;
  if (*p)
    *p++ = '\0';
  rest = trim_inplace(p);

  if (name_eq(directive, ".text")) {
    if (*rest != '\0') {
      asm_fail(h, line, ".text does not take arguments");
      return -1;
    }
    return 0;
  }
  if (name_eq(directive, ".local") || name_eq(directive, ".globl") ||
      name_eq(directive, ".global")) {
    if (*rest == '\0' || strchr(rest, ',') || strchr(rest, ' ') ||
        strchr(rest, '\t')) {
      asm_fail(h, line, "%s requires exactly one symbol", directive);
      return -1;
    }
    name = rest;
    if (!valid_symbol_name(name)) {
      asm_fail(h, line, "invalid symbol name '%s'", name);
      return -1;
    }
    if (strcmp(name, h->name) == 0)
      h->global = name_eq(directive, ".globl") ||
                  name_eq(directive, ".global");
    return 0;
  }
  if (name_eq(directive, ".type")) {
    comma = strchr(rest, ',');
    if (!comma) {
      asm_fail(h, line, ".type requires 'symbol, @function'");
      return -1;
    }
    *comma = '\0';
    name = trim_inplace(rest);
    type = trim_inplace(comma + 1);
    if (!valid_symbol_name(name)) {
      asm_fail(h, line, "invalid symbol name '%s'", name);
      return -1;
    }
    if (!name_eq(type, "@function") && !name_eq(type, "%function") &&
        !name_eq(type, "@object") && !name_eq(type, "%object")) {
      asm_fail(h, line, "unsupported .type '%s'", type);
      return -1;
    }
    return 0;
  }
  asm_fail(h, line, "unsupported directive '%s'", directive);
  return -1;
}

static int process_line(Helper *h, char *line_text, int line) {
  char *hash;
  char *p;
  char *sp;
  size_t len;

  hash = strchr(line_text, '#');
  if (hash)
    *hash = '\0';
  p = trim_inplace(line_text);
  if (*p == '\0')
    return 0;

  sp = p;
  while (*sp && !isspace((unsigned char)*sp))
    sp++;
  len = (size_t)(sp - p);
  if (len > 0 && p[len - 1] == ':') {
    p[len - 1] = '\0';
    if (!valid_symbol_name(p)) {
      asm_fail(h, line, "invalid label name '%s'", p);
      return -1;
    }
    if (add_label(h, p, h->code_len, line) != 0)
      return -1;
    sp = trim_inplace(sp);
    if (*sp != '\0')
      return process_instruction(h, sp, line);
    return 0;
  }
  if (p[0] == '.')
    return process_directive(h, p, line);
  return process_instruction(h, p, line);
}

static int finish_helper(Helper *h) {
  size_t i;
  size_t out = 0;

  for (i = 0; i < h->nrelocs; i++) {
    AsmReloc *rel = &h->relocs[i];
    int label_index = -1;
    if (rel->symbol)
      label_index = find_label(h, rel->symbol);
    if (label_index >= 0) {
      size_t label_off = h->labels[label_index].offset;
      if (rel->kind == X86_RELOC_PCREL32) {
        int64_t disp;
        if (rel->offset > h->code_len || h->code_len - rel->offset < 4) {
          asm_fail(h, rel->line, "internal error: relocation field out of range");
          return -1;
        }
        disp = (int64_t)label_off - (int64_t)rel->offset + rel->addend;
        if (disp < INT32_MIN || disp > INT32_MAX) {
          asm_fail(h, rel->line,
                   "displacement to label '%s' exceeds 32-bit range",
                   rel->symbol);
          return -1;
        }
        {
          uint32_t u = (uint32_t)(int32_t)disp;
          h->code[rel->offset + 0] = (uint8_t)(u & 0xffu);
          h->code[rel->offset + 1] = (uint8_t)((u >> 8) & 0xffu);
          h->code[rel->offset + 2] = (uint8_t)((u >> 16) & 0xffu);
          h->code[rel->offset + 3] = (uint8_t)((u >> 24) & 0xffu);
        }
        free(rel->symbol);
        rel->symbol = NULL;
        continue;
      }
      if (rel->kind == X86_RELOC_ABSOLUTE64) {
        if (rel->addend > INT64_MAX - (int64_t)label_off) {
          asm_fail(h, rel->line, "local symbol addend overflow");
          return -1;
        }
        rel->addend += (int64_t)label_off;
        rel->section_target = 1;
        free(rel->symbol);
        rel->symbol = NULL;
        h->relocs[out++] = *rel;
        continue;
      }
      asm_fail(h, rel->line, "unsupported local relocation kind");
      return -1;
    } else if (rel->symbol && strncmp(rel->symbol, ".L", 2) == 0) {
      asm_fail(h, rel->line, "undefined local label '%s'", rel->symbol);
      return -1;
    } else if (rel->kind != X86_RELOC_PCREL32 &&
               rel->kind != X86_RELOC_ABSOLUTE64) {
      asm_fail(h, rel->line, "unsupported relocation kind");
      return -1;
    }
    h->relocs[out++] = *rel;
  }
  h->nrelocs = out;
  return 0;
}

static int assemble_helper(Helper *h, const char *body) {
  char *copy;
  char *p;
  int line = 1;

  copy = strdup(body);
  if (!copy) {
    asm_set_error("inline asm helper '%s': out of memory", h->name);
    return -1;
  }
  p = copy;
  while (p) {
    char *nl = strchr(p, '\n');
    char *next = NULL;
    size_t len;
    if (nl) {
      *nl = '\0';
      next = nl + 1;
    }
    len = strlen(p);
    if (len > 0 && p[len - 1] == '\r')
      p[len - 1] = '\0';
    if (process_line(h, p, line) != 0) {
      free(copy);
      return -1;
    }
    p = next;
    line++;
  }
  free(copy);
  return finish_helper(h);
}

static void helper_cleanup(Helper *h) {
  size_t i;
  free(h->code);
  h->code = NULL;
  h->code_len = h->code_cap = 0;
  for (i = 0; i < h->nlabels; i++)
    free(h->labels[i].name);
  free(h->labels);
  h->labels = NULL;
  h->nlabels = h->label_cap = 0;
  for (i = 0; i < h->nrelocs; i++)
    free(h->relocs[i].symbol);
  free(h->relocs);
  h->relocs = NULL;
  h->nrelocs = h->reloc_cap = 0;
}

static int object_fail(X86Object *obj) {
  const char *msg = x86_object_error(obj);
  asm_set_error("object: %s", msg && *msg ? msg : "unknown object error");
  return -1;
}

typedef struct {
  char *name;
  X86SymbolId id;
} UndefSym;

static X86SymbolId undef_lookup(UndefSym *syms, size_t count,
                                const char *name, int *found) {
  size_t i;
  for (i = 0; i < count; i++) {
    if (strcmp(syms[i].name, name) == 0) {
      *found = 1;
      return syms[i].id;
    }
  }
  *found = 0;
  return X86_SYMBOL_NONE;
}

static void free_undefs(UndefSym *syms, size_t count) {
  size_t i;
  for (i = 0; i < count; i++)
    free(syms[i].name);
  free(syms);
}

static int append_to_object(X86Object *obj, Helper *helpers, size_t count,
                            uint64_t text_offset, uint64_t *out_text_size) {
  uint64_t cursor = text_offset;
  size_t i, j;
  UndefSym *undefs = NULL;
  size_t nundefs = 0;
  size_t undef_cap = 0;

  for (i = 0; i < count; i++) {
    Helper *h = &helpers[i];
    uint64_t aligned;
    if (cursor > UINT64_MAX - (ASM_ALIGN - 1)) {
      asm_set_error("inline asm: text offset overflow");
      free_undefs(undefs, nundefs);
      return -1;
    }
    aligned = (cursor + (ASM_ALIGN - 1)) & ~(uint64_t)(ASM_ALIGN - 1);
    if (x86_object_section_align(obj, X86_SECTION_TEXT, ASM_ALIGN) != 0) {
      free_undefs(undefs, nundefs);
      object_fail(obj);
      return -1;
    }
    h->text_offset = aligned;
    if ((uint64_t)h->code_len > UINT64_MAX - aligned) {
      asm_set_error("inline asm: text size overflow");
      free_undefs(undefs, nundefs);
      return -1;
    }
    if (x86_object_section_append(obj, X86_SECTION_TEXT, h->code,
                                  h->code_len) != 0) {
      free_undefs(undefs, nundefs);
      object_fail(obj);
      return -1;
    }
    cursor = aligned + (uint64_t)h->code_len;
  }

  for (i = 0; i < count; i++) {
    Helper *h = &helpers[i];
    int lidx = find_label(h, h->name);
    uint64_t label_off = lidx >= 0 ? (uint64_t)h->labels[lidx].offset : 0;
    uint64_t size;
    X86SymbolBinding binding =
        h->global ? X86_SYMBOL_GLOBAL : X86_SYMBOL_LOCAL;
    X86SymbolId existing;
    if (x86_object_find_symbol(obj, h->name, &existing) == 0) {
      asm_set_error("inline asm helper '%s' is already defined in the object",
                    h->name);
      free_undefs(undefs, nundefs);
      return -1;
    }
    if (label_off > (uint64_t)h->code_len) {
      asm_set_error("inline asm helper '%s': label offset out of range",
                    h->name);
      free_undefs(undefs, nundefs);
      return -1;
    }
    size = (uint64_t)h->code_len - label_off;
    if (x86_object_add_symbol(obj, h->name, X86_SECTION_TEXT,
                              h->text_offset + label_off, size,
                              X86_SYMBOL_FUNCTION, binding, &h->sym_id) != 0) {
      free_undefs(undefs, nundefs);
      object_fail(obj);
      return -1;
    }
  }

  for (i = 0; i < count; i++) {
    Helper *h = &helpers[i];
    for (j = 0; j < h->nrelocs; j++) {
      AsmReloc *rel = &h->relocs[j];
      uint64_t field_off;
      if (rel->offset > (uint64_t)h->code_len ||
          (uint64_t)h->code_len - rel->offset <
              (rel->kind == X86_RELOC_ABSOLUTE64 ? 8u : 4u)) {
        asm_set_error("inline asm helper '%s' line %d: relocation overflow",
                      h->name, rel->line);
        free_undefs(undefs, nundefs);
        return -1;
      }
      if ((uint64_t)rel->offset > UINT64_MAX - h->text_offset) {
        asm_set_error("inline asm helper '%s': relocation offset overflow",
                      h->name);
        free_undefs(undefs, nundefs);
        return -1;
      }
      field_off = h->text_offset + (uint64_t)rel->offset;
      if (rel->section_target) {
        int64_t addend;
        if (h->text_offset > (uint64_t)INT64_MAX ||
            rel->addend > INT64_MAX - (int64_t)h->text_offset) {
          asm_set_error("inline asm helper '%s': relocation addend overflow",
                        h->name);
          free_undefs(undefs, nundefs);
          return -1;
        }
        addend = rel->addend + (int64_t)h->text_offset;
        if (x86_object_add_section_reloc(obj, X86_SECTION_TEXT, field_off,
                                         X86_RELOC_ABS64, X86_SECTION_TEXT,
                                         addend) != 0) {
          free_undefs(undefs, nundefs);
          object_fail(obj);
          return -1;
        }
        continue;
      }
      {
        X86SymbolId target = X86_SYMBOL_NONE;
        X86RelocKind kind;
        int found_helper = 0;
        size_t k;
        for (k = 0; k < count; k++) {
          if (strcmp(helpers[k].name, rel->symbol) == 0) {
            target = helpers[k].sym_id;
            found_helper = 1;
            break;
          }
        }
        if (!found_helper) {
          int found = 0;
          target = undef_lookup(undefs, nundefs, rel->symbol, &found);
          if (!found) {
            char *copy;
            X86SymbolId id;
            /* Bind to a symbol already defined in the object (e.g. a
               function or data object emitted by the code generator)
               instead of creating a duplicate undefined name. */
            int find_rc = x86_object_find_symbol(obj, rel->symbol, &id);
            if (find_rc < 0) {
              free_undefs(undefs, nundefs);
              object_fail(obj);
              return -1;
            }
            if (find_rc == 1) {
              if (x86_object_add_undefined(obj, rel->symbol, &id) != 0) {
                free_undefs(undefs, nundefs);
                object_fail(obj);
                return -1;
              }
              if (nundefs == undef_cap) {
                size_t newcap = undef_cap ? undef_cap * 2 : 8;
                UndefSym *grown = realloc(undefs, newcap * sizeof *grown);
                if (!grown) {
                  asm_set_error("inline asm: out of memory");
                  free_undefs(undefs, nundefs);
                  return -1;
                }
                undefs = grown;
                undef_cap = newcap;
              }
              copy = strdup(rel->symbol);
              if (!copy) {
                asm_set_error("inline asm: out of memory");
                free_undefs(undefs, nundefs);
                return -1;
              }
              undefs[nundefs].name = copy;
              undefs[nundefs].id = id;
              nundefs++;
            }
            target = id;
          }
        }
        kind = rel->kind == X86_RELOC_ABSOLUTE64 ? X86_RELOC_ABS64
                                                  : X86_RELOC_PC32;
        if (x86_object_add_reloc(obj, X86_SECTION_TEXT, field_off, kind,
                                 target, rel->addend) != 0) {
          free_undefs(undefs, nundefs);
          object_fail(obj);
          return -1;
        }
      }
    }
  }

  free_undefs(undefs, nundefs);
  if (out_text_size)
    *out_text_size = cursor;
  return 0;
}

int x86_assemble_helpers_at(X86Object *obj, const IrModule *module,
                            uint64_t text_offset, uint64_t *out_text_size,
                            const char **error) {
  const IrAsmHelper *mh;
  Helper *helpers = NULL;
  size_t count = 0;
  size_t i;
  int rc = -1;

  asm_error_text[0] = '\0';
  if (error)
    *error = NULL;
  if (!obj) {
    asm_set_error("object is NULL");
    goto done;
  }
  if (!module) {
    asm_set_error("module is NULL");
    goto done;
  }
  if (!module->asm_first) {
    if (out_text_size)
      *out_text_size = text_offset;
    return 0;
  }
  for (mh = module->asm_first; mh; mh = mh->next) {
    if (!mh->name || mh->name[0] == '\0') {
      asm_set_error("inline asm helper has an empty name");
      goto done;
    }
    if (!mh->body) {
      asm_set_error("inline asm helper '%s' has a NULL body", mh->name);
      goto done;
    }
    count++;
  }
  helpers = calloc(count, sizeof *helpers);
  if (!helpers) {
    asm_set_error("out of memory allocating inline asm helpers");
    goto done;
  }
  for (i = 0, mh = module->asm_first; mh; mh = mh->next, i++) {
    size_t j;
    for (j = 0; j < i; j++) {
      if (strcmp(helpers[j].name, mh->name) == 0) {
        asm_set_error("duplicate inline asm helper name '%s'", mh->name);
        goto done;
      }
    }
    helpers[i].name = mh->name;
    if (assemble_helper(&helpers[i], mh->body) != 0)
      goto done;
  }
  if (append_to_object(obj, helpers, count, text_offset, out_text_size) != 0)
    goto done;
  rc = 0;

done:
  if (helpers) {
    for (i = 0; i < count; i++)
      helper_cleanup(&helpers[i]);
    free(helpers);
  }
  if (error)
    *error = rc == 0 ? NULL : asm_error_text;
  return rc;
}

int x86_assemble_helpers(X86Object *obj, const IrModule *module,
                         const char **error) {
  return x86_assemble_helpers_at(obj, module, 0, NULL, error);
}
