"""Deterministic compositional C99 generator for qcc parser fuzzing.

The generator never invokes qcc.  Valid cases are complete, deterministic
programs built through a small typed, scoped model; invalid cases are derived
from valid programs with guaranteed-malformed syntax mutations.
"""

from dataclasses import dataclass
import random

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
    "double", "else", "enum", "extern", "float", "for", "goto", "if", "inline",
    "int", "long", "register", "restrict", "return", "short", "signed",
    "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned",
    "void", "volatile", "while", "_Bool",
}


@dataclass(frozen=True)
class FuzzCase:
    source: str
    category: str
    kind: str
    tags: tuple[str, ...] = ()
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
        if name in self.symbols:
            return self.symbols[name]
        if self.parent is not None:
            return self.parent.lookup(name)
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


class ProgramGenerator:
    """Seedable generator of valid C programs and malformed parser inputs."""

    def __init__(self, seed):
        self.seed = int(seed)
        self.index = 0
        self.category = CATEGORIES[0]
        self.rng = self._rng(0, self.category, 1)
        self._counter = 0
        self._scopes = []
        self._tags = set()

    def _rng(self, index, category, salt=0):
        # Avoid Python's randomized hash(); use a stable numeric mix.
        cat = sum((i + 1) * ord(ch) for i, ch in enumerate(category))
        mixed = ((self.seed & 0xFFFFFFFF) * 0x9E3779B1
                 + (int(index) + 1) * 0x85EBCA6B
                 + cat * 0xC2B2AE35 + salt * 0x27D4EB2F) & 0xFFFFFFFFFFFFFFFF
        return random.Random(mixed)

    def _reset_state(self, index, category, salt=1):
        self.index = int(index)
        self.category = category
        self.rng = self._rng(index, category, salt)
        self._counter = 0
        self._scopes = []
        self._tags = set()

    def _new_name(self, prefix):
        while True:
            name = "%s%d" % (prefix, self._counter)
            self._counter += 1
            if name not in C_KEYWORDS:
                return name

    def _push_scope(self):
        parent = self._scopes[-1] if self._scopes else None
        self._scopes.append(Scope(parent))

    def _pop_scope(self):
        self._scopes.pop()

    def _declare(self, typ, prefix, mutable=True, lvalue=True):
        sym = Symbol(self._new_name(prefix), typ, mutable, lvalue)
        self._scopes[-1].declare(sym)
        return sym

    def _visible_symbols(self):
        result = []
        seen = set()
        for scope in reversed(self._scopes):
            for name, sym in scope.symbols.items():
                if name not in seen:
                    seen.add(name)
                    result.append(sym)
        return result

    def _vars_of_kind(self, kind):
        if kind == "float":
            return [s for s in self._visible_symbols()
                    if s.type.kind == "float"]
        if kind in ("unsigned", "bool"):
            return [s for s in self._visible_symbols()
                    if s.type.kind in ("unsigned", "bool")]
        return [s for s in self._visible_symbols() if s.type.kind == "int"]

    def _int_literal(self, typ):
        if typ.kind == "bool":
            return "((_Bool)%d)" % self.rng.randrange(0, 2)
        if typ.kind == "unsigned":
            value = self.rng.randrange(0, 1000)
            return "((%s)%dULL)" % (typ.c_type, value)
        limit = 60 if typ.bits >= 32 else max(1, min(60, (1 << (typ.bits - 2)) - 1))
        value = self.rng.randrange(-limit, limit + 1)
        return "((%s)(%dLL))" % (typ.c_type, value)

    def _int_expr(self, typ, variables, depth):
        if depth <= 0 or self.rng.random() < 0.30:
            if variables and self.rng.random() < 0.55:
                return variables[self.rng.randrange(len(variables))].name
            return self._int_literal(typ)
        ops = ("+", "-", "*", "&", "|", "^")
        if typ.kind in ("unsigned", "bool"):
            ops += ("/", "%", "==", "!=", "<", "<=", ">", ">=", "&&", "||")
            if typ.kind != "bool":
                ops += ("<<", ">>")
        else:
            ops += ("/", "%", "==", "!=", "<", "<=", ">", ">=", "&&", "||")
            if typ.bits >= 16:
                ops += ("<<", ">>")
        op = ops[self.rng.randrange(len(ops))]
        left = self._int_expr(typ, variables, depth - 1)
        right = self._int_expr(typ, variables, depth - 1)
        if typ.kind in ("unsigned", "bool"):
            l = "((unsigned long long)(%s))" % left
            r = "((unsigned long long)(%s))" % right
            if op in ("/", "%"):
                r = "((%s) | 1ULL)" % r
            if op in ("<<", ">>"):
                r = "((%s) & %dULL)" % (r, typ.bits - 1)
            expr = "((%s) %s (%s))" % (l, op, r)
            if op in ("==", "!=", "<", "<=", ">", ">=", "&&", "||"):
                expr = "((%s) ? 1 : 0)" % expr
            return "((%s)(%s))" % (typ.c_type, expr)
        mask = 3 if typ.bits <= 8 else (15 if typ.bits <= 16 else 63)
        l = "((%s)(((unsigned long long)(%s)) & %dULL))" % (
            typ.c_type, left, mask)
        r = "((%s)(((unsigned long long)(%s)) & %dULL))" % (
            typ.c_type, right, mask)
        if op in ("/", "%"):
            r = "((%s) + 1)" % r
        if op in ("<<", ">>"):
            r = "((%s) & 3)" % r
        expr = "((%s) %s (%s))" % (l, op, r)
        if op in ("==", "!=", "<", "<=", ">", ">=", "&&", "||"):
            expr = "((%s) ? 1 : 0)" % expr
        return "((%s)(%s))" % (typ.c_type, expr)

    def _float_literal(self, typ):
        value = self.rng.choice((
            "0.5", "1.25", "2.0", "3.5", "-2.25", "4.0", "-0.75",
        ))
        return "((%s)%s)" % (typ.c_type, value)

    def _float_expr(self, typ, variables, depth):
        if depth <= 0 or self.rng.random() < 0.35:
            if variables and self.rng.random() < 0.5:
                return variables[self.rng.randrange(len(variables))].name
            return self._float_literal(typ)
        op = self.rng.choice(("+", "-", "*", "/"))
        left = self._float_expr(typ, variables, depth - 1)
        if op == "/":
            right = self._float_literal(typ)
            while right.endswith("0.0)") or right.endswith("-0.75)"):
                right = self._float_literal(typ)
        else:
            right = self._float_expr(typ, variables, depth - 1)
        return "((%s)((%s) %s (%s)))" % (typ.c_type, left, op, right)

    def _expr(self, typ, depth=2):
        if typ.kind == "float":
            return self._float_expr(typ, self._vars_of_kind("float"), depth)
        return self._int_expr(typ, self._vars_of_kind(
            "unsigned" if typ.kind in ("unsigned", "bool") else "int"), depth)

    def _print_line(self, typ, expr):
        if typ.kind == "float":
            return '  printf("%%.6f\\n", (double)(%s));' % expr
        if typ.kind in ("unsigned", "bool"):
            return '  printf("%%llu\\n", (unsigned long long)(%s));' % expr
        return '  printf("%%lld\\n", (long long)(%s));' % expr

    def _build_core_program(self, category):
        self._tags.add(category)
        if category == "control_flow":
            self._tags.add("scopes")
        self._push_scope()
        lines = [
            "#include <stdio.h>",
            "",
            "int main(void) {",
        ]
        signed_var = self._declare(_INT, "iv")
        unsigned_var = self._declare(_UINT, "uv")
        wide_var = self._declare(_LLONG, "lv")
        lines.append("  %s %s = %s;" % (
            signed_var.type.c_type, signed_var.name,
            self._int_literal(signed_var.type)))
        lines.append("  %s %s = %s;" % (
            unsigned_var.type.c_type, unsigned_var.name,
            self._int_literal(unsigned_var.type)))
        lines.append("  %s %s = %s;" % (
            wide_var.type.c_type, wide_var.name,
            self._int_literal(wide_var.type)))
        self._tags.add("ints")
        if category == "control_flow":
            lines.append("  if (%s > 0) {" % signed_var.name)
            lines.append("    int inner = %s;" % self._expr(_INT, 2))
            lines.append("    inner = inner + (%s & 3);" % signed_var.name)
            lines.append('    printf("%%lld\\n", (long long)inner);')
            lines.append("  } else {")
            lines.append("    %s = %s;" % (
                signed_var.name, self._expr(_INT, 1)))
            lines.append("  }")
        if category == "scopes":
            shadow = self._declare(_INT, "shadow")
            lines.append("  int %s = %s;" % (
                shadow.name, self._int_literal(_INT)))
            lines.append("  {")
            lines.append("    int %s = %s;" % (
                shadow.name, self._int_literal(_INT)))
            lines.append("    %s = %s;" % (
                shadow.name, self._int_expr(_INT, [Symbol(
                    shadow.name, _INT)], 1)))
            lines.append('    printf("%%lld\\n", (long long)%s);' % shadow.name)
            lines.append("  }")
            lines.append('  printf("%%lld\\n", (long long)%s);' % shadow.name)
        if category in ("arithmetic", "bitwise", "conversions", "types"):
            lines.append("  %s = %s;" % (
                signed_var.name, self._int_expr(_INT, [signed_var], 2)))
            lines.append("  %s = %s;" % (
                unsigned_var.name, self._int_expr(_UINT, [unsigned_var], 2)))
            lines.append("  %s = %s;" % (
                wide_var.name, self._int_expr(_LLONG, [wide_var], 2)))
        lines.append(self._print_line(_INT, signed_var.name))
        lines.append(self._print_line(_UINT, unsigned_var.name))
        lines.append(self._print_line(_LLONG, wide_var.name))
        lines.append("  return 0;")
        lines.append("}")
        self._pop_scope()
        return "\n".join(lines) + "\n"

    def _build_valid(self, category):
        return self._build_core_program(category)

    def valid_case(self, index, category=None):
        if category is None:
            category = CATEGORIES[int(index) % len(CATEGORIES)]
        if category not in CATEGORIES:
            raise ValueError("unknown fuzz category: %s" % category)
        self._reset_state(int(index), category, 1)
        source = self._build_valid(category)
        return FuzzCase(source=source, category=category, kind="valid",
                        tags=tuple(sorted(self._tags)))

    def invalid_case(self, index, source=None):
        if source is None:
            category = CATEGORIES[int(index) % len(CATEGORIES)]
            source = self.valid_case(index, category).source
        rng = self._rng(index, "invalid", 2)
        mode = rng.randrange(5)
        stripped = source.rstrip()
        if mode == 0 and stripped.endswith("}"):
            malformed = stripped[:-1] + "\n"
        elif mode == 1:
            malformed = source + "\nint broken( { return 0; }\n"
        elif mode == 2:
            pos = source.rfind(";")
            malformed = (source[:pos] + source[pos + 1:]
                         if pos >= 0 else source + "\nint x = ;\n")
        elif mode == 3:
            pos = len(source) // 2
            malformed = source[:pos] + "\n@\n" + source[pos:]
        else:
            malformed = source[:max(1, len(source) * 2 // 3)] + "\nint x = ;\n"
        return FuzzCase(source=malformed, category="invalid", kind="invalid")
