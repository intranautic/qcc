"""Deterministic grammar-driven C source generator for qcc parser fuzzing.

The generator never invokes qcc.  Valid cases are complete, deterministic C99
programs intended for differential compile-and-run checks.  Invalid cases are
derived from valid programs with guaranteed-malformed syntax mutations.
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
)

_U_CONSTANTS = (
    "0u", "1u", "2u", "3u", "5u", "7u", "11u", "13u", "17u", "23u",
    "31u", "37u", "53u", "97u", "127u", "255u",
)


@dataclass(frozen=True)
class FuzzCase:
    source: str
    category: str
    kind: str


class ProgramGenerator:
    """Seedable generator of valid C programs and malformed parser inputs."""

    def __init__(self, seed):
        self.seed = int(seed)

    def _rng(self, index, category, salt=0):
        # Avoid Python's randomized hash(); use a stable numeric mix.
        cat = sum((i + 1) * ord(ch) for i, ch in enumerate(category))
        mixed = ((self.seed & 0xFFFFFFFF) * 0x9E3779B1
                 + (int(index) + 1) * 0x85EBCA6B
                 + cat * 0xC2B2AE35 + salt * 0x27D4EB2F) & 0xFFFFFFFFFFFFFFFF
        return random.Random(mixed)

    def _u_expr(self, rng, variables, depth):
        if depth <= 0 or rng.random() < 0.28:
            if variables and rng.random() < 0.55:
                return rng.choice(variables)
            return rng.choice(_U_CONSTANTS)
        kind = rng.randrange(8)
        left = self._u_expr(rng, variables, depth - 1)
        right = self._u_expr(rng, variables, depth - 1)
        if kind == 0:
            return "(%s + %s)" % (left, right)
        if kind == 1:
            return "(%s - %s)" % (left, right)
        if kind == 2:
            return "(%s * %s)" % (left, right)
        if kind == 3:
            return "(%s ^ %s)" % (left, right)
        if kind == 4:
            return "(%s & %s)" % (left, right)
        if kind == 5:
            return "(%s | %s)" % (left, right)
        if kind == 6:
            return "(%s / ((%s & 7u) + 1u))" % (left, right)
        if rng.random() < 0.5:
            return "((%s & 255u) << %du)" % (left, rng.randrange(0, 8))
        return "((%s & 65535u) >> %du)" % (left, rng.randrange(0, 8))

    def _valid_arithmetic(self, rng):
        a = self._u_expr(rng, ["a", "b"], 3)
        b = self._u_expr(rng, ["a", "b"], 2)
        c = self._u_expr(rng, ["a", "b"], 2)
        products = ["%u" % (rng.randrange(1, 100) * rng.randrange(1, 50))
                    for _ in range(2)]
        return """#include <stdio.h>

static unsigned int mix(unsigned int a, unsigned int b) {
  unsigned int t0 = %s;
  unsigned int t1 = %s;
  unsigned int t2 = %s;
  return (t0 ^ t1) + (t2 - (a * 3u));
}

int main(void) {
  printf("%%u\\n", mix(%s, %s));
  printf("%%u\\n", mix(%s, %s));
  printf("%%u\\n", (%s + %s) * 3u);
  return 0;
}
""" % (a, b, c, rng.choice(_U_CONSTANTS), rng.choice(_U_CONSTANTS),
       rng.choice(_U_CONSTANTS), rng.choice(_U_CONSTANTS),
       products[0], products[1])

    def _valid_bitwise(self, rng):
        mask = rng.choice(("0xFFu", "0x5555u", "0xFFFFu", "0x0F0Fu"))
        shift = rng.randrange(1, 8)
        left = self._u_expr(rng, ["x", "y"], 2)
        right = self._u_expr(rng, ["x", "y"], 2)
        vals = [rng.randrange(0, 256) for _ in range(3)]
        return """#include <stdio.h>

static unsigned int bits(unsigned int x, unsigned int y) {
  unsigned int a = (%s) & %s;
  unsigned int b = (%s) | (1u << %du);
  return ((a ^ b) >> %du) ^ (~a & %s);
}

int main(void) {
  unsigned int x = %du, y = %du;
  printf("%%u %%u\\n", bits(x, y), bits(y, x));
  printf("%%u\\n", ((x & %s) | (y << %du)) ^ (x >> 2u));
  printf("%%u\\n", (x > y) ? (x - y) : (y - x));
  return 0;
}
""" % (left, mask, right, shift, shift, rng.choice(_U_CONSTANTS),
       vals[0], vals[1], mask, rng.randrange(0, 4))

    def _valid_literals(self, rng):
        c1 = rng.choice(("'A'", "'z'", "'0'", "'\\n'", "'\\t'", "'\\x41'", "'\\101'"))
        c2 = rng.choice(("'B'", "'\\x42'", "'\\102'", "'?'", "'\\\\'"))
        dec = rng.randrange(1, 999)
        hexval = rng.randrange(1, 999)
        octval = rng.randrange(1, 511)
        d1 = rng.randrange(1, 20)
        d2 = rng.randrange(1, 20)
        return """#include <stdio.h>

int main(void) {
  printf("%%d %%d %%d\\n", %s, %s, %du + 0x%XU + 0%oU);
  printf("%%ld %%lu\\n", %dL, %dUL);
  printf("%%s\\n", "escapes: \\" quote, \\\\ slash, tab\\t.");
  printf("%%.2f %%.2f\\n", %d.25 + %d.5, (%d.5 / 2.0));
  return 0;
}
""" % (c1, c2, dec, hexval, octval, dec, dec + hexval,
       d1, d2, d1)

    def _valid_conversions(self, rng):
        u1 = rng.randrange(1, 200)
        u2 = rng.randrange(1, 120)
        iv = rng.choice((7, 12, -5, -9, 21))
        return """#include <stdio.h>

static int widen(unsigned char c, signed char s, unsigned short us, short sh) {
  int a = (int)c;
  int b = (int)s;
  unsigned int u = (unsigned int)us;
  long l = (long)sh + (long)a;
  return (int)(l + (long)u) + b;
}

int main(void) {
  unsigned char uc = (unsigned char)%du;
  signed char sc = (signed char)-%du;
  unsigned short us = (unsigned short)%du;
  short sh = (short)-%du;
  unsigned char wrap = %du;
  wrap += %du;
  int i = %d;
  i += (int)wrap;
  unsigned int ui = (unsigned int)uc + (unsigned int)us;
  long l = (long)(unsigned int)i + (long)ui;
  printf("%%d %%d %%u %%ld\\n", widen(uc, sc, us, sh), (int)sc, ui, l);
  printf("%%u %%d %%ld\\n", (unsigned)wrap, i, (long)(ui * 3u));
  return 0;
}
""" % (u1, u2, u1 + 17, u2 + 9, u1, u2, iv)

    def _valid_control_flow(self, rng):
        limit = rng.randrange(4, 10)
        threshold = rng.randrange(2, 6)
        increment = rng.choice((1, 2, 3))
        return """#include <stdio.h>

static int flow(int n) {
  int sum = 0;
  int i;
  for (i = 0; i < n; i++) {
    if (i %% 3 == 0)
      continue;
    if (i >= %du)
      break;
    sum += i * %du;
  }
  if (sum %% 2 == 0) sum += %du;
  else sum -= %du;
  i = 0;
  while (i < %du) {
    sum += i;
    i++;
  }
  do {
    sum -= 1;
  } while (sum > 50);
  return (n > %du) ? sum : -sum;
}

int main(void) {
  int a = flow(%du);
  int b = flow(%du);
  int c = (a && (b || !a)) ? (a + b) : (a - b);
  printf("%%d %%d %%d\\n", a, b, c);
  return 0;
}
""" % (threshold, increment, rng.choice((1, 3, 5)), rng.choice((1, 2, 4)),
       limit, threshold, limit - 1, limit)

    def _valid_arrays(self, rng):
        n = rng.randrange(3, 6)
        vals = [rng.randrange(0, 50) for _ in range(5)]
        return """#include <stdio.h>

static int flat[5] = {%d, %d, %d, %d, %d};
static int grid[2][3] = {{%d, %d, %d}, {%d, %d, %d}};
static int designated[5] = {[1] = %d, [3] = %d};

static int row_sum(const int *p, int n) {
  int total = 0;
  int i;
  for (i = 0; i < n; i++) total += p[i];
  return total;
}

int main(void) {
  int *p = flat;
  int total = 0;
  int i;
  for (i = 0; i < 3; i++) {
    total += p[i * 2];
  }
  printf("%%d %%d %%d\\n", row_sum(flat, 5), row_sum(flat + 2, 2), total);
  printf("%%d %%d %%d %%d\\n", grid[0][1], grid[1][2], designated[1], designated[3]);
  return 0;
}
""" % (vals[0], vals[1], vals[2], vals[3], vals[4],
       vals[1], vals[2], vals[3], vals[4], vals[0], vals[2],
       vals[0] + 1, vals[1] + 2)

    def _valid_records(self, rng):
        a = rng.randrange(1, 30)
        b = rng.randrange(1, 30)
        delta = rng.randrange(1, 7)
        return """#include <stdio.h>

struct Pair {
  int a;
  int b;
};

struct Box {
  struct Pair pair;
  int values[3];
};

static struct Pair initial = { .b = %d, .a = %d };
static struct Box box = { { %d, %d }, { %d, %d, %d } };

static void bump(struct Pair *p, int d) {
  p->a += d;
  p->b -= d;
}

static int sum_box(const struct Box *p) {
  return p->pair.a + p->pair.b + p->values[0] + p->values[1] + p->values[2];
}

int main(void) {
  bump(&initial, %d);
  printf("%%d %%d\\n", initial.a, initial.b);
  printf("%%d %%d\\n", sum_box(&box), box.values[1]);
  return 0;
}
""" % (b, a, a, b, a + 1, b + 2, a + b, delta)

    def _valid_pointers(self, rng):
        vals = [rng.randrange(1, 40) for _ in range(4)]
        return """#include <stdio.h>

static int values[4] = {%d, %d, %d, %d};
static int add_one(int x) { return x + 1; }
static int twice(int x) { return x * 2; }

int main(void) {
  int *p = values;
  int *q = &values[2];
  int (*fn)(int) = add_one;
  int x = %d;
  int *px = &x;
  *px = (*px) + *p;
  printf("%%d %%d %%ld %%d\\n", *p, q[-1], (long)(q - p), *px);
  printf("%%d %%d\\n", fn(*p), (fn == add_one) ? twice(q[1]) : 0);
  return 0;
}
""" % (vals[0], vals[1], vals[2], vals[3], vals[0] + vals[1])

    def _valid_functions(self, rng):
        a = rng.randrange(5, 20)
        b = rng.randrange(2, 12)
        n = rng.randrange(3, 7)
        return """#include <stdio.h>
#include <stdarg.h>

static unsigned int gcd(unsigned int a, unsigned int b);
static unsigned int fib(unsigned int n) {
  return n < 2u ? n : fib(n - 1u) + fib(n - 2u);
}

static unsigned int gcd(unsigned int a, unsigned int b) {
  while (b != 0u) {
    unsigned int t = a %% b;
    a = b;
    b = t;
  }
  return a;
}

static int sum_ints(int count, ...) {
  va_list ap;
  int total = 0;
  int i;
  va_start(ap, count);
  for (i = 0; i < count; i++) total += va_arg(ap, int);
  va_end(ap);
  return total;
}

int main(void) {
  printf("%%u %%u %%d\\n", gcd(%du, %du), fib(%du), sum_ints(4, 1, 2, 3, 4));
  printf("%%d\\n", sum_ints(3, %d, %d, %d));
  return 0;
}
""" % (a, b, n, a, b, n)

    def _valid_globals(self, rng):
        start = rng.randrange(2, 9)
        step = rng.randrange(1, 5)
        return """#include <stdio.h>

static int counter = %d;
int shared_value = %d;
static const int limit = %d;

static int bump(void) {
  static int local = 3;
  local += counter + %d;
  return local;
}

int main(void) {
  int a = bump();
  counter += 2;
  shared_value -= 1;
  printf("%%d %%d %%d %%d\\n", a, bump(), shared_value, limit);
  return 0;
}
""" % (start, step, start + step, step)

    def _valid_preprocessing(self, rng):
        scale = rng.randrange(2, 9)
        add = rng.randrange(2, 8)
        return """#include <stdio.h>

#define SCALE %d
#define ADD(a, b) ((a) + (b))
#define ENABLED 1

#if defined(ENABLED) && SCALE > 2
#define PICK %d
#else
#define PICK 99
#endif

#ifdef PICK
static int chosen = PICK;
#else
static int chosen = 0;
#endif

int main(void) {
  int x = ADD(SCALE, %d);
  printf("%%d %%d %%d\\n", chosen, x, SCALE * 2);
  return 0;
}
""" % (scale, add, scale + add)

    def _valid_switch(self, rng):
        sel = rng.randrange(0, 5)
        return """#include <stdio.h>

enum Kind { KIND_ZERO = 0, KIND_TWO = 2, KIND_FIVE = 5 };

static int classify(int x) {
  int result = 0;
  switch (x) {
    case KIND_ZERO:
      result = 1;
      break;
    case 1:
    case 2:
      result = 2;
      break;
    default:
      result = 3;
      break;
  }
  switch (x) {
    case 0:
      result += 10;
      break;
    case 1:
      result += 20;
      /* fall through */
    case 2:
      result += 30;
      break;
    default:
      result += 40;
      break;
  }
  return result;
}

int main(void) {
  printf("%%d %%d %%d %%d\\n", classify(%d), classify(1), classify(2), classify(7));
  return 0;
}
""" % (sel,)

    def _build_valid(self, category, rng):
        builders = {
            "arithmetic": self._valid_arithmetic,
            "bitwise": self._valid_bitwise,
            "literals": self._valid_literals,
            "conversions": self._valid_conversions,
            "control_flow": self._valid_control_flow,
            "arrays": self._valid_arrays,
            "records": self._valid_records,
            "pointers": self._valid_pointers,
            "functions": self._valid_functions,
            "globals": self._valid_globals,
            "preprocessing": self._valid_preprocessing,
            "switch": self._valid_switch,
        }
        return builders[category](rng)

    def valid_case(self, index, category=None):
        if category is None:
            category = CATEGORIES[int(index) % len(CATEGORIES)]
        if category not in CATEGORIES:
            raise ValueError("unknown fuzz category: %s" % category)
        rng = self._rng(index, category, 1)
        source = self._build_valid(category, rng)
        return FuzzCase(source=source, category=category, kind="valid")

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
