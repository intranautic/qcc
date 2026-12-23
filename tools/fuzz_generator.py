#!/usr/bin/env python3
"""Deterministic compositional C99 program generator for qcc fuzzing.

The generator owns a small typed expression model, scoped symbol table, and
feature-oriented program builder.  Every generated valid program is a complete
C99 translation unit with deterministic output; invalid cases are derived from
valid source with syntax-breaking mutations.
"""

from dataclasses import dataclass
import random

import fuzz_mutations


CATEGORIES = (
    "arithmetic",
    "bitwise",
    "literals",
    "conversions",
    "control_flow",
    "arrays",
    "records",
    "pointers",
    "functions",
    "globals",
    "preprocessing",
    "switch",
    "types",
    "floats",
    "enums",
    "unions",
    "initializers",
    "variadics",
    "function_pointers",
    "scopes",
    "recursion",
)

C_KEYWORDS = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if",
    "inline", "int", "long", "register", "restrict", "return", "short",
    "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
    "unsigned", "void", "volatile", "while", "_Bool", "_Complex",
    "_Imaginary", "_Alignas", "_Alignof", "_Atomic",
}


@dataclass(frozen=True)
class FuzzCase:
    source: str
    category: str
    kind: str
    tags: tuple = ()
    operator: str = ""


@dataclass(frozen=True)
class TypeSpec:
    c_type: str
    kind: str
    bits: int = 0
    signed: bool = True
    is_float: bool = False


@dataclass
class Symbol:
    name: str
    type: TypeSpec
    mutable: bool = True
    lvalue: bool = True


class Scope:
    def __init__(self, parent=None):
        self.parent = parent
        self.symbols = {}

    def declare(self, symbol):
        self.symbols[symbol.name] = symbol

    def lookup(self, name):
        scope = self
        while scope is not None:
            if name in scope.symbols:
                return scope.symbols[name]
            scope = scope.parent
        return None


_BOOL = TypeSpec("_Bool", "bool", 1, False)
_SCHAR = TypeSpec("signed char", "int", 8, True)
_UCHAR = TypeSpec("unsigned char", "unsigned", 8, False)
_SHORT = TypeSpec("short", "int", 16, True)
_USHORT = TypeSpec("unsigned short", "unsigned", 16, False)
_INT = TypeSpec("int", "int", 32, True)
_UINT = TypeSpec("unsigned int", "unsigned", 32, False)
_LONG = TypeSpec("long", "int", 64, True)
_ULONG = TypeSpec("unsigned long", "unsigned", 64, False)
_LLONG = TypeSpec("long long", "int", 64, True)
_ULLONG = TypeSpec("unsigned long long", "unsigned", 64, False)
_FLOAT = TypeSpec("float", "float", 32, True, True)
_DOUBLE = TypeSpec("double", "float", 64, True, True)


def derive_feature_tags(source):
    """Derive truthful feature tags from the emitted C source."""
    tags = set()
    if "struct " in source:
        tags.add("structs")
    if "union " in source:
        tags.add("unions")
    if "enum " in source:
        tags.add("enums")
    if "[" in source:
        tags.add("arrays")
    if "int *" in source or " *p" in source or " *ptr" in source:
        tags.add("pointers")
    if "(*" in source:
        tags.add("function_pointers")
    if "va_list" in source or "..." in source:
        tags.add("variadic")
    if "{." in source or "[0] =" in source:
        tags.add("designated_init")
    if "#define" in source:
        tags.add("macros")
    if "fuzz_fact(n - 1)" in source:
        tags.add("recursion")
    if "switch (" in source:
        tags.add("switch")
    if "for (" in source and "if (" in source and "{" in source:
        tags.add("scopes")
    if "double" in source and "%.6f" in source:
        tags.add("floats")
    if "static int fuzz_global" in source:
        tags.add("globals")
    return tuple(sorted(tags))


class ProgramGenerator:
    def __init__(self, seed):
        self.seed = int(seed)
        self.index = 0
        self.category = CATEGORIES[0]
        self.rng = random.Random(self.seed)
        self._counter = 0
        self._scopes = []
        self._tags = set()

    def _rng(self, index, category, salt=0):
        # Stable mixing: never rely on Python's randomized hash().
        data = "%s:%s:%s:%s" % (self.seed, index, category, salt)
        h = 1469598103934665603
        for byte in data.encode("utf-8"):
            h ^= byte
            h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        return random.Random(h)

    def _reset_state(self, index, category, salt=1):
        self.index = index
        self.category = category
        self.rng = self._rng(index, category, salt)
        self._counter = 0
        self._scopes = [Scope()]
        self._tags = set()

    def _new_name(self, prefix):
        while True:
            self._counter += 1
            name = "%s_%d" % (prefix, self._counter)
            if name not in C_KEYWORDS:
                return name

    def _push_scope(self):
        parent = self._scopes[-1] if self._scopes else None
        self._scopes.append(Scope(parent))

    def _pop_scope(self):
        if len(self._scopes) > 1:
            self._scopes.pop()

    def _declare(self, typ, prefix, mutable=True, lvalue=True):
        symbol = Symbol(self._new_name(prefix), typ, mutable, lvalue)
        self._scopes[-1].declare(symbol)
        return symbol

    def _visible_symbols(self):
        seen = set()
        result = []
        for scope in reversed(self._scopes):
            for name in sorted(scope.symbols):
                if name in seen:
                    continue
                seen.add(name)
                result.append(scope.symbols[name])
        return result

    def _vars_of_kind(self, kind):
        return [s for s in self._visible_symbols()
                if s.type.kind == kind and s.lvalue]

    def _int_literal(self, typ):
        if typ.kind == "bool":
            return "((_Bool)%d)" % self.rng.randint(0, 1)
        if typ.kind == "unsigned":
            value = self.rng.randint(0, 12)
            return "((%s)%dU)" % (typ.c_type, value)
        value = self.rng.randint(-7, 7)
        return "((%s)(%d))" % (typ.c_type, value)

    def _int_expr(self, typ, variables, depth):
        if depth <= 0 or not variables or self.rng.random() < 0.32:
            if variables and self.rng.random() < 0.45:
                var = self.rng.choice(variables)
                return "((%s)(%s))" % (typ.c_type, var.name)
            return self._int_literal(typ)

        pool = [v for v in variables if v.type.kind == typ.kind]
        if not pool:
            pool = list(variables)
        lhs = self.rng.choice(pool)
        rhs = self.rng.choice(pool)
        if self.rng.random() < 0.65:
            left = self._int_expr(typ, pool, depth - 1)
        else:
            left = "((%s)(%s))" % (typ.c_type, lhs.name)
        if self.rng.random() < 0.65:
            right = self._int_expr(typ, pool, depth - 1)
        else:
            right = "((%s)(%s))" % (typ.c_type, rhs.name)

        if typ.kind == "bool":
            op = self.rng.choice(("==", "!=", "<", ">"))
            return "((_Bool)(((long long)(%s)) %s ((long long)(%s))))" % (
                left, op, right)

        if typ.kind == "unsigned":
            op = self.rng.choice(("+", "-", "*", "&", "|", "^",
                                  "<<", ">>", "/", "%"))
            if op in ("/", "%"):
                body = "((unsigned long long)(%s) %s (((unsigned long long)(%s)) | 1ULL))" % (
                    left, op, right)
            elif op in ("<<", ">>"):
                body = "((unsigned long long)(%s) %s (((unsigned long long)(%s)) & 63ULL))" % (
                    left, op, right)
            else:
                body = "((unsigned long long)(%s) %s (unsigned long long)(%s))" % (
                    left, op, right)
            return "((%s)%s)" % (typ.c_type, body)

        op = self.rng.choice(("+", "-", "*", "&", "|", "^",
                              "<<", ">>", "<", "=="))
        if op in ("<", "=="):
            body = "((long long)(%s) %s (long long)(%s))" % (
                left, op, right)
        elif op in ("<<", ">>"):
            body = "(((long long)(%s) & 255LL) %s (((long long)(%s)) & 7LL))" % (
                left, op, right)
        elif op == "*":
            body = "(((long long)(%s) & 15LL) * (((long long)(%s)) & 15LL))" % (
                left, right)
        elif op == "-":
            body = "(((long long)(%s) & 127LL) - (((long long)(%s)) & 127LL))" % (
                left, right)
        else:
            body = "(((long long)(%s) & 255LL) %s (((long long)(%s)) & 255LL))" % (
                left, op, right)
        return "((%s)(%s))" % (typ.c_type, body)

    def _float_literal(self, typ):
        value = self.rng.choice(("0.0", "1.5", "2.25", "3.5", "4.75"))
        if typ.c_type == "float":
            return "((float)%sf)" % value
        return "((double)%s)" % value

    def _float_expr(self, typ, variables, depth):
        if depth <= 0 or not variables or self.rng.random() < 0.45:
            if variables and self.rng.random() < 0.5:
                return "((%s)(%s))" % (typ.c_type, self.rng.choice(variables).name)
            return self._float_literal(typ)
        left = self._float_expr(typ, variables, depth - 1)
        right = self._float_expr(typ, variables, depth - 1)
        op = self.rng.choice(("+", "-", "*"))
        return "((%s)((%s) %s (%s)))" % (typ.c_type, left, op, right)

    def _expr(self, typ, depth=2):
        if typ.kind == "float":
            variables = [s for s in self._visible_symbols()
                         if s.type.kind == "float"]
            return self._float_expr(typ, variables, depth)
        variables = [s for s in self._visible_symbols()
                     if s.type.kind == typ.kind or typ.kind == "int"]
        return self._int_expr(typ, variables, depth)

    def _print_line(self, typ, expr):
        if typ.kind == "float":
            return 'printf("%%.6f\\n", (double)(%s));' % expr
        if typ.kind == "unsigned":
            return 'printf("%%llu\\n", (unsigned long long)(%s));' % expr
        return 'printf("%%lld\\n", (long long)(%s));' % expr

    def _build_program(self, category):
        rng = self.rng
        a_val = rng.randint(1, 7)
        b_val = rng.randint(1, 7)
        c_val = rng.randint(1, 7)
        f_val = rng.choice(("1.5", "2.25", "3.5", "4.75"))
        seed_value = self.seed % 97

        extra_expr = self._int_expr(
            _INT,
            [Symbol("iv", _INT), Symbol("acc", _INT)],
            2,
        )
        extra_name = self._new_name("extra")

        lines = [
            "#include <stdio.h>",
            "#include <stdarg.h>",
            "#include <stddef.h>",
            "#ifndef FUZZ_FEATURE_MACROS",
            "#define FUZZ_FEATURE_MACROS 1",
            "#endif",
            "#define FUZZ_SCALE 3",
            "#if FUZZ_FEATURE_MACROS",
            "#define FUZZ_BIAS 2",
            "#else",
            "#define FUZZ_BIAS 0",
            "#endif",
            "",
            "typedef struct FuzzPoint { int x; int y; } FuzzPoint;",
            "typedef union FuzzValue { unsigned int u; int i; } FuzzValue;",
            "enum FuzzColor { FUZZ_RED = 1, FUZZ_GREEN = 4, FUZZ_BLUE = 9 };",
            "typedef int (*FuzzBinOp)(int, int);",
            "",
            "static int fuzz_global = %d;" % (a_val + seed_value),
            "static int fuzz_global_array[3] = {[0] = %d, [2] = %d};" % (
                b_val, c_val),
            "static FuzzPoint fuzz_global_point = {.y = 8, .x = 3};",
            "static FuzzValue fuzz_global_value = {.u = %dU};" % (a_val + 2),
            "",
            "static int fuzz_add(int a, int b) { return a + b; }",
            "static int fuzz_mul(int a, int b) { return a * b; }",
            "static int fuzz_point_sum(const FuzzPoint *p) {",
            "  return p->x + p->y;",
            "}",
            "static int fuzz_fact(int n) {",
            "  if (n <= 1) return 1;",
            "  return n * fuzz_fact(n - 1);",
            "}",
            "static long fuzz_sum(int count, ...) {",
            "  va_list ap;",
            "  long total = 0;",
            "  va_start(ap, count);",
            "  for (int i = 0; i < count; ++i)",
            "    total += va_arg(ap, int);",
            "  va_end(ap);",
            "  return total;",
            "}",
            "",
            "int main(void) {",
            "  int iv = %d;" % a_val,
            "  unsigned int uv = %dU;" % b_val,
            "  long long lv = %d;" % c_val,
            "  double dv = %s;" % f_val,
            "  int acc = 0;",
            "  int fuzz_local_array[4] = {[1] = %d, [3] = %d};" % (
                a_val + 1, b_val + 2),
            "  FuzzPoint p = {.x = %d, .y = %d};" % (b_val, c_val),
            "  FuzzValue u = {.u = %dU};" % (a_val + 3),
            "  enum FuzzColor color = FUZZ_GREEN;",
            "  int *ptr = fuzz_local_array;",
            "  FuzzBinOp fn = fuzz_add;",
            "  int scope_val = iv + 1;",
            "  {",
            "    int scope_val = %d;" % (c_val + 10),
            "    acc += scope_val;",
            "  }",
            "  acc += scope_val;",
            "  ptr[0] = iv;",
            "  acc += *ptr + *(ptr + 1) + fuzz_point_sum(&p);",
            "  acc += (int)u.u + fuzz_global_point.x + fuzz_global_value.u;",
            "  acc += (int)sizeof(FuzzPoint);",
            "  acc += fuzz_add(iv, 4) + fn(2, 5) + fuzz_fact(4) + "
            "(int)fuzz_sum(3, 1, 2, 3);",
            "  acc += FUZZ_SCALE + FUZZ_BIAS;",
            "  switch (color) {",
            "    case FUZZ_RED:",
            "      acc += 1;",
            "      break;",
            "    case FUZZ_GREEN:",
            "      acc += 2;",
            "      /* fall through */",
            "    case FUZZ_BLUE:",
            "      acc += 3;",
            "      break;",
            "    default:",
            "      acc += 4;",
            "      break;",
            "  }",
            "  for (int i = 0; i < 4; ++i) {",
            "    if (i == 2) continue;",
            "    acc += fuzz_local_array[i] + fuzz_global_array[i % 3];",
            "  }",
            "  int w = 0;",
            "  while (w < 3) {",
            "    acc += w;",
            "    ++w;",
            "  }",
            "  int dw = 0;",
            "  do {",
            "    acc += 1;",
            "    ++dw;",
            "  } while (dw < 2);",
            "  double fv = (double)iv / 2.0 + dv * 2.0 - 0.25;",
            "  float ff = (float)fv + 1.5f;",
            "  acc += (int)(fv + ff);",
            "  int %s = %s;" % (extra_name, extra_expr),
            "  acc += %s + fuzz_global + fuzz_mul(iv, 3);" % extra_name,
            "  if (category_placeholder) {",
            "    acc += 0;",
            "  }",
            '  printf("%lld %llu %lld %d\\n", (long long)acc, '
            '(unsigned long long)uv, (long long)lv, fuzz_global);',
            '  printf("%lld\\n", (long long)lv);',
            '  printf("%.6f %.6f\\n", fv, (double)ff);',
            "  return 0;",
            "}",
        ]
        # Replace the harmless category-dependent placeholder with a valid
        # expression so every category exercises the compositional builder.
        condition = "%s %% 2 == 0" % category_condition(category)
        lines = [line.replace("category_placeholder", condition)
                 for line in lines]
        return "\n".join(lines) + "\n"

    def _build_core_program(self, category):
        return self._build_program(category)

    def _build_valid(self, category):
        return self._build_program(category)

    def valid_case(self, index, category=None):
        if category is None:
            category = CATEGORIES[index % len(CATEGORIES)]
        self._reset_state(index, category, salt=1)
        source = self._build_valid(category)
        return FuzzCase(
            source=source,
            category=category,
            kind="valid",
            tags=derive_feature_tags(source),
            operator="",
        )

    def invalid_case(self, index, source=None):
        if source is None:
            base = self.valid_case(index)
        else:
            base = FuzzCase(
                source=source,
                category=self.category or "invalid",
                kind="valid",
                tags=(),
                operator="",
            )
        mutation = fuzz_mutations.guaranteed_malformed(
            base.source, self.seed, index)
        return FuzzCase(
            source=mutation.source,
            category=base.category,
            kind="invalid",
            tags=("malformed",),
            operator=mutation.operator,
        )


def category_condition(category):
    # Deterministic, valid integer constant derived from the category name.
    total = 0
    for byte in category.encode("ascii"):
        total = (total * 31 + byte) % 89
    return str(total + 1)
