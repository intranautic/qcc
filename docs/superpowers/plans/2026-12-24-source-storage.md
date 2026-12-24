# Source Storage Optimization Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Cut qcc's per-`Source` steady memory from ~25x to ~1.2x file size, remove the double-copy read and the stage-buffered translate, with byte-identical diagnostics.

**Architecture:** Replace the per-logical-character `phys_start`/`phys_end` arrays with a checkpoint-compressed `SourceSpan` list behind `source_phys_start`/`source_phys_end` accessors; fuse translate's two passes into one streaming pass that borrows `contents` as `logical` for clean files; pre-size `source_fill` from `fstat`.

**Tech Stack:** C99 (`-std=c99 -D_DEFAULT_SOURCE`), POSIX (`fstat`/`fileno`/`S_ISREG`/`mkstemp`), GNU make, python3 test runners.

**Spec:** `docs/superpowers/specs/2026-12-24-source-storage-design.md`

## Global Constraints

- All commands run from the win32 host through WSL. `make unit` means
  `wsl.exe -e make -C /home/folly/qcc unit`; `git add …` means
  `wsl.exe -e git -C /home/folly/qcc add …`. Steps below write the plain
  command. Repo paths inside commands are Linux paths (`/home/folly/qcc`, `/tmp`).
- Zero observable behavior change: same `logical` bytes, same physical spans the
  lexer sees, same `source_position` results, same diagnostic text. Every task
  that changes code ends with `make check` green.
- `source_translate` stays idempotent; `source_translate(NULL) == -1`; empty
  input translates to `"\n"` with `logical_size == 1`.
- Sentinel rule: an accessor lookup at `j == logical_size` (live via
  `lexer_pp_fail`, src/lexer.c:733) returns `source->size`.
- House style: C99, 2-space indent, `/* */` comments, K&R braces (match
  src/source.c); commit subjects like `source: …`; commit by path
  (`git add -- <paths> && git commit -m "<msg>" -- <paths>`).
- No new dependencies. No changes to `source_position`, the preprocessor, or
  token fields (everything outside lexer.c that mentions `phys_start`/`phys_end`
  touches *token* fields, which are untouched).

## Review Focus

Input classes the spec implies but no ordinary test exercises; each is pinned
by a test in the owning task.

1. **NUL bytes inside source text** — the pass must be size-driven, never
   `strlen`; `logical` may contain NULs and may alias `contents`. Pinned in
   Task 3 (`"a\0b\n"` block).
2. **Incomplete trigraph at the end of input** (`"a??"`, `"??="` as the last
   bytes) — the greedy scan must not read past `n` and must still match the
   two-pass semantics. Pinned in Task 3 (`"a??"` and `"??="` blocks).
3. **Splice edge cases** — `??/\n` (file empty after splice) and backslash +
   CRLF: both vanish, and the appended trailing newline gets checkpoint
   `(n, n)`. Pinned in Task 3 (`"??/\n"` and `"a\\\r\nb"` blocks).
4. **Mixed line terminators** (CR, CRLF-as-one, LF) — the count-then-allocate
   rewrite of `source_index_lines` must not undercount (heap overflow, caught
   by ASan) or overcount. Pinned in Task 4 (`"a\r\nb\rc\nd"` block).
5. **Sentinel lookup at `j == logical_size`** — accessors return
   `source->size`, never an out-of-bounds read. Pinned in Task 2 (crlf and
   splice accessor asserts) and re-run by Tasks 3–5.

---

### Task 1: Baseline evidence (no product code)

**Files:**
- Create: `docs/superpowers/plans/2026-12-24-source-storage-evidence.md`
- Throwaway (never committed): `/tmp/qcc_big.c`, `/tmp/bench_source.c`, `/tmp/bench_source`

**Interfaces:**
- Consumes: nothing.
- Produces: recorded before-numbers that Task 6 compares against. The big file
  and the bench program are regenerated identically in Task 6.

- [ ] **Step 1: Generate the stress source**

```sh
awk 'BEGIN {for (i = 0; i < 150000; i++) printf "int f%d(void) { return %d; }\n", i, i}' > /tmp/qcc_big.c
wc -c /tmp/qcc_big.c   # expect ~4.5 MB; must contain no '?', '\\', '\r'
```

- [ ] **Step 2: Build qcc**

Run: `make qcc`. If the bundled-qbe fetch fails, skip Step 3 and record that.

- [ ] **Step 3: Measure whole-compiler peak RSS (best effort)**

If `/usr/bin/time -v` exists, run `./qcc /tmp/qcc_big.c -o /tmp/qcc_big_bin`
under it with a 300 s budget; record maximum resident set size and wall time.
If it is missing, fails, or times out, record why and move on — the bench is
the primary evidence.

- [ ] **Step 4: Write and run the bench program**

Save as `/tmp/bench_source.c`:

```c
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "qcc/source.h"

static long peak_rss_kb(void) {
  FILE *f = fopen("/proc/self/status", "r");
  char line[128];
  long kb = 0;
  while (f && fgets(line, sizeof line, f))
    if (sscanf(line, "VmHWM: %ld kB", &kb) == 1)
      break;
  if (f)
    fclose(f);
  return kb;
}

int main(int argc, char **argv) {
  const char *path = argv[1];
  int rounds = argc > 2 ? atoi(argv[2]) : 20;
  clock_t t0 = clock();
  for (int r = 0; r < rounds; r++) {
    Source *s = source_create(path);
    if (!s || source_fill(s) != 1 || source_translate(s) != 0) {
      printf("bench: fill/translate failed\n");
      return 1;
    }
    if (s->logical_size != s->size) { /* clean LF-only file: identity */
      printf("bench: unexpected logical size\n");
      return 2;
    }
    source_destroy(s);
  }
  printf("rounds=%d cpu=%.3fs peak_rss=%ldkB\n", rounds,
         (double)(clock() - t0) / CLOCKS_PER_SEC, peak_rss_kb());
  return 0;
}
```

Compile from the repo root:
`cc -D_DEFAULT_SOURCE -Iinclude -std=c99 -O2 /tmp/bench_source.c src/source.c -o /tmp/bench_source`
Run: `/tmp/bench_source /tmp/qcc_big.c 20`. Expected: `unexpected logical size`
must NOT appear; record `cpu=` and `peak_rss=`.

- [ ] **Step 5: Record and commit**

Write `docs/superpowers/plans/2026-12-24-source-storage-evidence.md` with the
method (commands verbatim) and the before-numbers. Commit:

```sh
git add -- docs/superpowers/plans/2026-12-24-source-storage-evidence.md
git commit -m "docs: record source storage baseline evidence" -- docs/superpowers/plans/2026-12-24-source-storage-evidence.md
```

### Task 2: Accessor seam over the existing arrays

**Files:**
- Modify: `include/qcc/source.h`, `src/source.c`, `src/lexer.c`, `tests/test_source.c`

**Interfaces:**
- Produces: `size_t source_phys_start(Source *source, size_t logical);` and
  `size_t source_phys_end(Source *source, size_t logical);` — declared in
  include/qcc/source.h, defined in src/source.c. Task 3 reimplements their
  bodies against checkpoints; these signatures never change again.

- [ ] **Step 1: Write the failing tests**

In `tests/test_source.c`, add to the crlf block (after the existing
`source_position` asserts, before `source_destroy`):

```c
assert(source_phys_start(source, 0) == 0);
assert(source_phys_end(source, 0) == 1);
assert(source_phys_start(source, 6) == 6); /* CRLF collapse */
assert(source_phys_end(source, 6) == 8);
assert(source_phys_start(source, 7) == 8);
assert(source_phys_end(source, 7) == 9);
assert(source_phys_start(source, 13) == 14);
assert(source_phys_end(source, 13) == 15);
assert(source_phys_start(source, source->logical_size) == source->size);
assert(source_phys_end(source, source->logical_size) == source->size);
```

Add to the splice block (before `source_destroy`):

```c
assert(source_phys_start(source, 0) == 0);
assert(source_phys_end(source, 0) == 1);
assert(source_phys_start(source, 1) == 3); /* first char after the splice */
assert(source_phys_end(source, 1) == 4);
assert(source_phys_start(source, 3) == 5); /* ??= trigraph, width 3 */
assert(source_phys_end(source, 3) == 8);
assert(source_phys_start(source, 6) == 10); /* appended newline */
assert(source_phys_end(source, 6) == 10);
assert(source_phys_start(source, source->logical_size) == source->size);
assert(source_phys_end(source, source->logical_size) == source->size);
```

- [ ] **Step 2: Run to verify they fail**

Run: `make build/test_source`. Expected: failure — undeclared
`source_phys_start` (compile error, or link error if the compiler only warns).

- [ ] **Step 3: Implement the accessors**

Declare both in include/qcc/source.h next to `source_position` with a doc
comment: "map a logical character index to its physical byte span in
`contents`; `logical >= logical_size` maps to the end-of-file sentinel
`source->size`". Define in src/source.c:

```c
size_t source_phys_start(Source *source, size_t logical) {
  if (!source)
    return 0;
  if (logical >= source->logical_size)
    return source->size;
  return source->phys_start[logical];
}
```

`source_phys_end` is identical with `phys_end` and, in the identity case, must
NOT return `logical + 1` — it returns `source->phys_end[logical]`.

- [ ] **Step 4: Run to verify they pass**

Run: `make unit`. Expected: PASS (all probes).

- [ ] **Step 5: Route the lexer through the accessors**

In `src/lexer.c`, replace exactly these five sites (line numbers are current):
line 733 `source->phys_start[logical]` → `source_phys_start(source, logical)`;
lines 764–765 `source->phys_start[i]` / `source->phys_end[i]` →
`source_phys_start(source, i)` / `source_phys_end(source, i)`; lines 864–865
`source->phys_start[start]` / `source->phys_end[end - 1]` →
`source_phys_start(source, start)` / `source_phys_end(source, end - 1)`.
The `source->logical` / `source->logical_size` reads at lines 752–753 stay.

- [ ] **Step 6: Verify the full suite**

Run: `make check`. Expected: PASS, byte-identical diagnostics.

- [ ] **Step 7: Commit**

```sh
git add -- include/qcc/source.h src/source.c src/lexer.c tests/test_source.c
git commit -m "source: add phys accessors and route the lexer through them" -- include/qcc/source.h src/source.c src/lexer.c tests/test_source.c
```

### Task 3: Checkpoint-compressed position map

**Files:**
- Modify: `include/qcc/source.h`, `src/source.c`, `tests/test_source.c`

**Interfaces:**
- Produces: public `typedef struct SourceSpan { size_t logical; size_t phys_start; size_t phys_end; } SourceSpan;`
  in include/qcc/source.h. In `struct source`, `size_t *phys_start;` and
  `size_t *phys_end;` are replaced by `SourceSpan *spans; size_t span_count;
  bool logical_borrowed;`. `logical`, `logical_size`, `line_starts`,
  `line_count` are unchanged.
- Consumes: the accessor signatures from Task 2; the existing
  `source_trigraph` helper; `source_index_lines` as-is.

- [ ] **Step 1: Write the failing tests**

Add to `tests/test_source.c` (each block follows the existing style; values
are verified against the current two-pass implementation):

```c
/* clean file: logical borrows contents, zero checkpoints */
source = source_create_memory("clean.c", "int main(void) { return 0; }\n",
                              strlen("int main(void) { return 0; }\n"));
assert(source_translate(source) == 0);
assert(source->logical == source->contents);
assert(source->logical_borrowed);
assert(source->span_count == 0);
assert(source->logical_size == source->size);
assert(source_phys_start(source, 5) == 5);
assert(source_phys_end(source, 5) == 6);
assert(source_phys_start(source, source->logical_size) == source->size);
assert(source_translate(source) == 0); /* idempotent, still borrowed */
assert(source->logical == source->contents && source->logical_borrowed);
source_destroy(source);

/* '?' present but no trigraph: still no edits, still borrowed */
source = source_create_memory("ternary.c", "int x = a ? b : c;\n",
                              strlen("int x = a ? b : c;\n"));
assert(source_translate(source) == 0);
assert(source->logical == source->contents);
assert(source->logical_borrowed);
assert(source->span_count == 0);
source_destroy(source);

/* ??/ is a trigraph backslash; backslash + newline splices to nothing */
source = source_create_memory("tgsplice.c", "??/\n", 4);
assert(source_translate(source) == 0);
assert(strcmp(source->logical, "\n") == 0);
assert(source->logical_size == 1);
assert(source_phys_start(source, 0) == 4);
assert(source_phys_end(source, 0) == 4);
assert(source_phys_start(source, 1) == 4); /* sentinel */
assert(source->span_count == 1);
source_destroy(source);

/* backslash + CRLF: both vanish; appended newline checkpoint */
source = source_create_memory("crlfsplice.c", "a\\\r\nb", 5);
assert(source_translate(source) == 0);
assert(strcmp(source->logical, "ab\n") == 0);
assert(source->logical_size == 3);
assert(source_phys_start(source, 0) == 0);
assert(source_phys_end(source, 0) == 1);
assert(source_phys_start(source, 1) == 4);
assert(source_phys_end(source, 1) == 5);
assert(source_phys_start(source, 2) == 5);
assert(source_phys_end(source, 2) == 5);
assert(source->span_count == 2);
source_position(source, 4, &line, &column);
assert(line == 2 && column == 1);
source_destroy(source);

/* NUL bytes pass through; size-driven, never strlen */
source = source_create_memory("nul.c", "a\0b\n", 4);
assert(source_translate(source) == 0);
assert(source->logical_size == 4);
assert(memcmp(source->logical, "a\0b\n", 4) == 0);
assert(source->logical == source->contents);
assert(source_phys_start(source, 1) == 1);
assert(source_phys_end(source, 1) == 2);
source_destroy(source);

/* incomplete trigraph at EOF: no over-read, plain '?' chars */
source = source_create_memory("partial.c", "a??", 3);
assert(source_translate(source) == 0);
assert(strcmp(source->logical, "a??\n") == 0);
assert(source->logical_size == 4);
assert(source_phys_start(source, 2) == 2);
assert(source_phys_end(source, 2) == 3);
assert(source_phys_start(source, 3) == 3); /* appended newline */
assert(source_phys_end(source, 3) == 3);
assert(source->span_count == 1);
source_destroy(source);

/* trigraph exactly at the last three bytes */
source = source_create_memory("tglast.c", "??=", 3);
assert(source_translate(source) == 0);
assert(strcmp(source->logical, "#\n") == 0);
assert(source->logical_size == 2);
assert(source_phys_start(source, 0) == 0);
assert(source_phys_end(source, 0) == 3);
assert(source_phys_start(source, 1) == 3);
assert(source_phys_end(source, 1) == 3);
assert(source->span_count == 2);
source_destroy(source);
```

Also add span-count pins to the existing blocks:
`assert(source->span_count == 1);` in the crlf block,
`assert(source->span_count == 3);` in the splice block.

- [ ] **Step 2: Run to verify they fail**

Run: `make build/test_source`. Expected: compile error — `logical_borrowed`
and `span_count` undeclared.

- [ ] **Step 3: Implement**

Header: add `SourceSpan`, swap the struct fields (update the field comments:
spans is "sorted by logical index; records where the logical→physical mapping
deviates from identity", `logical_borrowed` is "logical aliases contents; do
not free"), and update the `source_translate` doc comment to say the map is
kept as checkpoints consulted via `source_phys_start`/`source_phys_end`.

`source_destroy`: replace `free(source->phys_start); free(source->phys_end);`
with `free(source->spans);`, and free `logical` only when
`!source->logical_borrowed`.

`source_translate` — one fused pass (this is the algorithm; the tests pin its
output):

- Fast path: if `contents` contains no `'\r'`, no `'?'`, and no `'\\'`
  (three `memchr` calls over `n` bytes), and `n > 0` and
  `contents[n-1] == '\n'`: no edit is possible — set
  `logical = contents; logical_size = n; logical_borrowed = true;` and go to
  the `source_index_lines` tail. No allocation at all.
- Otherwise: `buf = malloc(n + 2)` (out ≤ n, plus possible appended newline
  and NUL). `spans`: dynamic array, initial capacity 16, doubling with the
  same overflow guard style as `source_fill`, shrunk at the end
  (`realloc` to `span_count * sizeof(SourceSpan)`, keep the old pointer on
  failure; when `span_count == 0`, `free` it and leave `spans == NULL`).
- Stream one phase-1 character at a time, exactly the old phase-1 scan:
  greedy trigraph (`?` `?` + table hit → replacement char, span `(i, i+3)`,
  `i += 3`), else `'\r'` → `'\n'` with span `(i, i + (CRLF ? 2 : 1))`, else
  the plain char with span `(i, i+1)`. Track a boolean `edited`, set by any
  trigraph, any CR (lone CR included — same length but different bytes), or
  any splice.
- Splice via a one-character hold: hold the previous phase-1 char; when the
  held char is `'\\'` (literal or trigraph-produced) and the next phase-1
  char is `'\n'` (including CRLF-derived), drop both and continue — this
  reproduces the old second pass exactly (`??/\n`, `\\` + CRLF, `\\` + `\\` +
  `\n`, trailing lone `\` all included). At end of input, emit the held char.
- `emit(c, ps, pe)`: compute the span the continuation rule predicts for
  output index `out` (identity `(out, out+1)` before any checkpoint; else
  `start = last.pe + (out - last.logical - 1)`, `end = start + 1`). If the
  actual span differs, push `SourceSpan{out, ps, pe}`. Then `buf[out++] = c`.
- Trailing newline: if `out == 0 || buf[out-1] != '\n'`, `emit('\n', n, n)`.
  Then `buf[out] = '\0'`.
- Retro-borrow: if `!edited && out == n && n > 0 && contents[n-1] == '\n'`,
  `free(buf)`, `logical = contents`, `logical_borrowed = true`,
  `logical_size = out`. Otherwise `logical = buf`, `logical_size = out`.
- Keep the preamble (`NULL`/`logical` already set → early returns) and the
  `source_index_lines` tail.

Accessors — replace the array bodies with the checkpoint lookup:

```c
/* binary search: index of the last span with logical <= j, or -1 */
```

`j >= logical_size` → `source->size`; no such span → identity (`j`, `j + 1`);
span `(i, ps, pe)`: `j == i` → `ps` / `pe`; else start is
`pe + (j - i - 1)`, end is start `+ 1`. Share one static helper that returns
the span index; both accessors call it.

- [ ] **Step 4: Run to verify they pass**

Run: `make unit`. Expected: PASS — including Task 2's exact-value accessor
asserts, unchanged.

- [ ] **Step 5: Verify diagnostics end to end**

Run: `make check`. Expected: PASS, byte-identical diagnostics.

- [ ] **Step 6: Verify under sanitizers**

Run: `make sanitize-check`. Expected: PASS.

- [ ] **Step 7: Commit**

```sh
git add -- include/qcc/source.h src/source.c tests/test_source.c
git commit -m "source: compress position maps into checkpoints" -- include/qcc/source.h src/source.c tests/test_source.c
```

### Task 4: Exact line_starts allocation

**Files:**
- Modify: `src/source.c`, `tests/test_source.c`

**Interfaces:**
- Consumes/Produces: none new — `source_index_lines` is static, its callers
  (`source_translate`) and `source_position` are unchanged.

- [ ] **Step 1: Write pinning tests (they pass on current code)**

Add to `tests/test_source.c`:

```c
source = source_create_memory("lines.c", "a\r\nb\rc\nd", 8);
assert(source_translate(source) == 0);
assert(source->line_count == 4);
source_position(source, 3, &line, &column);
assert(line == 2 && column == 1);
source_position(source, 5, &line, &column);
assert(line == 3 && column == 1);
source_position(source, 7, &line, &column);
assert(line == 4 && column == 1);
source_destroy(source);

source = source_create_memory("oneline.c", "abc", 3);
assert(source_translate(source) == 0);
assert(source->line_count == 1);
source_position(source, 2, &line, &column);
assert(line == 1 && column == 3);
source_destroy(source);
```

Run: `make build/test_source` then `/home/folly/qcc/build/test_source`.
Expected: PASS (these pin current behavior; the refactor must not move them).

- [ ] **Step 2: Refactor `source_index_lines`**

Two passes over `contents`: first count the terminators exactly as the fill
loop classifies them (CR followed by LF counts once), `count = 1 + terminators`;
then `malloc(count * sizeof(size_t))` and fill with the identical loop
(`starts[0] = 0`, one entry per terminator). Drop the `(n + 2)` allocation.

- [ ] **Step 3: Run tests, diagnostics, sanitizers**

Run: `make unit`, `make check`, `make sanitize-check`. Expected: all PASS
(an undercount would overflow under ASan).

- [ ] **Step 4: Commit**

```sh
git add -- src/source.c tests/test_source.c
git commit -m "source: size the line index exactly" -- src/source.c tests/test_source.c
```

### Task 5: Pre-sized source_fill

**Files:**
- Modify: `src/source.c`, `tests/test_source.c`

**Interfaces:**
- Consumes/Produces: none new — `source_fill`'s contract is unchanged
  (1 on filled, 0 on error, idempotent when `contents` is set).

- [ ] **Step 1: Write pinning tests (they pass on current code)**

Add a helper near the top of `tests/test_source.c` (after `capture_stderr`;
`unistd.h` is already included):

```c
static Source* source_from_temp(const char *data, size_t length) {
  char path[] = "/tmp/qcc_test_source_XXXXXX";
  int fd = mkstemp(path);
  FILE *out;
  Source *source;
  assert(fd >= 0);
  out = fdopen(fd, "wb");
  assert(out != NULL);
  if (length > 0)
    assert(fwrite(data, 1, length, out) == length);
  fclose(out);
  source = source_create(path);
  unlink(path);
  return source;
}
```

Add blocks to `main`:

```c
/* regular file: exact-size read, contents byte-identical */
{
  size_t big = 100000;
  char *pattern = malloc(big);
  for (size_t i = 0; i < big; i++)
    pattern[i] = (char)('a' + i % 26);
  source = source_from_temp(pattern, big);
  assert(source != NULL);
  assert(source_fill(source) == 1);
  assert(source->is_ready);
  assert(source->size == big);
  assert(memcmp(source->contents, pattern, big) == 0);
  assert(source_translate(source) == 0);
  assert(source->logical_borrowed); /* pattern has no '?', '\\', '\r' */
  assert(source->logical_size == big);
  source_destroy(source);
  free(pattern);
}

/* empty regular file */
source = source_from_temp("", 0);
assert(source != NULL);
assert(source_fill(source) == 1);
assert(source->size == 0);
assert(source->contents[0] == '\0');
source_destroy(source);

/* large generated file: fill + translate at ~2.8 MB */
{
  enum { LINES = 100000 };
  size_t cap = (size_t)LINES * 34;
  char *text = malloc(cap);
  size_t len = 0;
  for (int i = 0; i < LINES; i++)
    len += (size_t)snprintf(text + len, cap - len,
                            "int f%d(void) { return %d; }\n", i, i);
  source = source_from_temp(text, len);
  assert(source != NULL);
  assert(source_fill(source) == 1);
  assert(source->size == len);
  assert(source_translate(source) == 0);
  assert(source->logical_borrowed);
  assert(source->logical_size == len);
  source_destroy(source);
  free(text);
}
```

Run: `make build/test_source` then `/home/folly/qcc/build/test_source`.
Expected: PASS on current code.

- [ ] **Step 2: Refactor `source_fill`**

Keep the preamble (`!source` → 0, `contents` set → 1, `!file` → 0) and the
tail (ferror → free+0, empty → `calloc(1, 1)`, else NUL-terminate, assign
`contents`/`cursor`/`size`/`is_ready`). Replace the body:

- `fstat(fileno(file))`; if regular and `(uintmax_t)st.st_size < SIZE_MAX`:
  `capacity = st_size + 1`, `contents = malloc(capacity)`,
  `size = fread(contents, 1, st_size, file)`. If `size < st_size`, go to the
  tail (short read = EOF/error). Otherwise probe one more byte
  (`fread(contents + size, 1, 1, file)`); if it returns 0, go to the tail —
  the exact case: one allocation, one read, no growth. If it returns 1,
  `size += 1` and fall into the growth loop (the file grew, or `/proc`-style
  `st_size == 0` content).
- Growth loop (also the pipe path, starting from `contents == NULL`): while
  there is not room for a full 8192-byte chunk plus the NUL, grow by doubling
  with the existing `SIZE_MAX / 2` guard; then
  `count = fread(contents + size, 1, room, file)` directly into the buffer
  tail — no stack chunk, no `memcpy`; `size += count`; break when
  `count < room`.
- Keep the `count > SIZE_MAX - size - 1` style overflow check before each
  accumulation.

- [ ] **Step 3: Run tests, diagnostics, sanitizers**

Run: `make unit` (the existing `/dev/fd` pipe test pins the non-seekable
path), `make check`, `make sanitize-check`. Expected: all PASS.

- [ ] **Step 4: Commit**

```sh
git add -- src/source.c tests/test_source.c
git commit -m "source: pre-size file reads" -- src/source.c tests/test_source.c
```

### Task 6: Full verification and after-evidence

**Files:**
- Modify: `docs/superpowers/plans/2026-12-24-source-storage-evidence.md`

**Interfaces:**
- Consumes: the bench method and before-numbers from Task 1.

- [ ] **Step 1: Run the complete suite**

Run: `make check-all` (unit, tests, e2e, negative, selfhost, sanitize).
Expected: PASS.

- [ ] **Step 2: Re-run the bench**

Rebuild with the Task 1 command (same `/tmp/bench_source.c`, same
`/tmp/qcc_big.c` — regenerate it if `/tmp` was cleared):
`cc -D_DEFAULT_SOURCE -Iinclude -std=c99 -O2 /tmp/bench_source.c src/source.c -o /tmp/bench_source`
then `/tmp/bench_source /tmp/qcc_big.c 20`. Re-run the qcc `/usr/bin/time -v`
measurement if it worked in Task 1.

- [ ] **Step 3: Compare and record**

Append the after-numbers and a before/after table to the evidence doc. The
bench peak RSS should drop by ≥10x for the single 4.5 MB source (~n×25 →
~n×1.2); cpu time should not regress materially. If the reduction is under
10x, stop and investigate before finishing. Commit:

```sh
git add -- docs/superpowers/plans/2026-12-24-source-storage-evidence.md
git commit -m "docs: record source storage optimization results" -- docs/superpowers/plans/2026-12-24-source-storage-evidence.md
```

- [ ] **Step 4: Report and review**

Report the evidence table to the human partner, then run the whole-branch
review required by the chosen execution method.
