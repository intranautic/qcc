# Source file reading and storage — design

## Intent and why

`src/source.c` is the file-reading/storage layer of qcc. Today it costs roughly
25x the file size in long-lived memory per `Source`, plus double-copy reads and
a double-buffered translate. Because every included header's `Source` stays
alive until the end of compilation (tokens hold `origin` pointers; `include.c`
keeps an origin map), this multiplies across the whole include graph: a project
with 5 MB of headers holds ~125 MB just in source storage. The goal is to cut
that to ~1.2–2x per source and remove the copy/churn overhead, with zero
observable behavior change (same logical text, same diagnostic positions).

## Goals

- Steady memory per `Source`: ~25x file size → ~1.2x (clean file) / ~2.2x
  (file with trigraphs/CRLF/splices).
- `source_fill`: no stack-chunk + memcpy double copy; exact pre-sized
  allocation for regular files; pipe fallback kept.
- `source_translate`: single pass, no intermediate stage buffers.
- Byte-identical diagnostics: same `logical`, same physical spans, same
  line/column mapping, same `phys_start`/`phys_end` values the lexer sees.

## Non-goals

- `mmap` (lifetime and teardown complexity for marginal gain).
- `uint32_t` offsets (checkpoints make array width irrelevant).
- Changing `source_position` semantics or preprocessor behavior.
- Changing any diagnostic text or position (e2e/negative tests pin them).

## Constraints

- `struct source` is public; `lexer.c` directly reads `logical`,
  `logical_size`, and indexes `phys_start`/`phys_end` at 5 sites
  (src/lexer.c:733, 764–765, 864–865). Those sites move to accessor
  functions; no other file touches the map fields.
- The sentinel lookup `phys_start[logical_size] == phys_end[logical_size] ==
  size` is live code (`lexer_pp_fail` can be called with `logical ==
  logical_size`); the accessors must reproduce it.
- `source_translate` stays idempotent; `source_translate(NULL) == -1`;
  an empty file translates to `"\n"` with `logical_size == 1`.
- POSIX (`fstat`, `fileno`, `S_ISREG`) is already the house style
  (src/error.c:148, src/main.c); CI is ubuntu-latest only.

## Approaches considered

- **A. Keep the struct and arrays as-is**: single-pass translate, pre-sized
  reads, exact `line_starts`. ~30% steady-memory cut only; the 16 bytes per
  character of `phys_start`/`phys_end` stay. Rejected: the per-header
  accumulation is the dominant cost and A leaves it intact.
- **B. Checkpoint-compressed position map (chosen)**: the logical→physical
  mapping deviates from identity only at trigraph, CRLF, and splice points,
  so store just those. 12x steady-memory cut, plus A's read/translate wins.
- **u32 arrays instead of `size_t`**: halves the maps but keeps 8 bytes per
  character and adds a 4 GB guard. Strictly worse than checkpoints.

## The design

### 1. `source_fill` (src/source.c)

- `fstat(fileno(file))`; if a regular file, allocate `st_size + 1` once and
  `fread` directly into the buffer, looping until EOF (short reads, and files
  that grow past `st_size`, still work: keep the growth path as fallback).
- Non-seekable descriptors (pipes, `qcc <(csmith)`) keep the doubling-growth
  loop, but read directly into the buffer tail — no stack chunk, no `memcpy`.
- Keep the overflow guards and the `ferror` check; still NUL-terminate.

### 2. Position map: checkpoints (include/qcc/source.h, src/source.c)

New public type and fields replacing `size_t *phys_start; size_t *phys_end`:

```c
typedef struct SourceSpan {
  size_t logical;     /* logical index this checkpoint describes */
  size_t phys_start;  /* physical start offset in contents */
  size_t phys_end;    /* physical end offset in contents */
} SourceSpan;

/* in struct source: */
char *logical;            /* owned, or borrowed from contents (see below) */
size_t logical_size;
SourceSpan *spans;        /* sorted by logical; deviations from identity */
size_t span_count;
bool logical_borrowed;    /* logical aliases contents; do not free */
```

Lookup rule (implemented by the accessors `source_phys_start(source, j)` /
`source_phys_end(source, j)`, binary search over `spans`):

- `j >= logical_size` → return `source->size` (the old sentinel).
- No checkpoint with `logical <= j` → identity: `phys_start = j`,
  `phys_end = j + 1`.
- Last checkpoint `(i, ps, pe)` with `i <= j`: if `j == i` → `(ps, pe)`;
  else `phys_start = pe + (j - i - 1)`, `phys_end = phys_start + 1`.

The translate pass emits a checkpoint exactly where the mapping deviates from
that continuation rule: trigraph (width 3), CRLF→LF (width 2), the first
logical char after a splice (physical gap), and the appended trailing newline
(`(n, n)`). Between checkpoints every char is width 1 and contiguous, which
the single-pass construction guarantees.

### 3. `source_translate` (src/source.c)

One fused pass over `contents`, no `stage` buffers:

- Phase 1 on the fly: trigraph replacement (greedy, left-to-right) and
  CRLF/CR→LF normalization.
- One-character hold for phase 2: hold each phase-1 character (with its
  physical span); when the held char is `\` (literal or from `??/`) and the
  next phase-1 char is `\n`, both vanish (splice). This reproduces the
  two-pass semantics exactly, including `??/\n` and `\` + CRLF.
- If the source had no edits at all and already ends in `\n`: `logical`
  borrows `contents` (`logical_borrowed = true`, zero copy, zero
  allocation). Otherwise allocate `logical` as today.
- Append the trailing newline when missing, with its checkpoint.
- Peak translate memory drops from ~33n to ≤ ~n (clean files: one span
  array of a few dozen bytes).

### 4. `source_index_lines` (src/source.c)

Two passes over `contents`: count line terminators (CR, CRLF-as-one, LF),
then allocate exactly `count` entries and fill. Drops the `(n+2) * 8`
over-allocation (~40x smaller for typical files). Same entries, same
binary search, same `source_position` results.

### 5. `lexer.c` updates

Mechanical replacement at the 5 sites: `source->phys_start[x]` →
`source_phys_start(source, x)`, `source->phys_end[x]` →
`source_phys_end(source, x)`. `logical`/`logical_size` reads unchanged.

### 6. Tests and verification

- Extend `tests/test_source.c`: accessor parity across checkpoints
  (trigraph, CRLF, splice, `??/\n` empty-after-splice, appended newline,
  alias case, `j == logical_size` sentinel), idempotency, empty file,
  pipe read, and a large generated source to exercise growth.
- `make check` (unit + e2e + negative) must pass unchanged — the e2e and
  negative suites pin diagnostic positions.
- `tools/run_sanitize.py` (ASan/UBSan) over the unit probes.
- Before/after evidence: peak RSS (`/usr/bin/time -v`) of `qcc` compiling a
  large generated file, and a micro-benchmark of `source_fill` +
  `source_translate` on a large file.

## What's left to the builder

Naming details of the accessor functions and `SourceSpan`, exact layout of
the new test cases, and the size of the generated stress file.
