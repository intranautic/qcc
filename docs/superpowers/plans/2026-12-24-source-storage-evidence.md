# Source storage optimization — evidence

Baseline ("before") numbers for the plan in
`docs/superpowers/plans/2026-12-24-source-storage.md`, recorded on 2026-12-24.

## Method

Test input (throwaway, not committed): `/tmp/qcc_big.c`, generated with awk —
150000 `int fN(void) { return N; }` lines, 5327780 bytes, LF-only, no `?`, no
`\`, no CR (verified with grep/awk).

```sh
# full pipeline (before-numbers via /usr/bin/time -v)
/usr/bin/time -v ./qcc /tmp/qcc_big.c -o /tmp/qcc_big_bin

# bench: source.c only, 20 rounds of create/fill/translate/destroy
cc -D_DEFAULT_SOURCE -Iinclude -std=c99 -O2 /tmp/bench_source.c src/source.c -o /tmp/bench_source
/tmp/bench_source /tmp/qcc_big.c 20
```

The bench program is reproduced in the plan's Task 1; it asserts
`logical_size == size` for the clean LF-only input (old translate maps it
1:1) and self-reports VmHWM from `/proc/self/status`.

## Before (baseline)

- `./qcc /tmp/qcc_big.c -o /tmp/qcc_big_bin` under `/usr/bin/time -v`:
  - peak RSS (maximum resident set size): **779932 kB**
  - wall: 5.44 s
  - exit status 1: qcc's own allocator reports `out of memory` at line 8193
    (`int f8192(void) { return 8192; }`) — the old source storage (~25x the
    file) pushes qcc's arena over its limit long before the 150000th
    function. Record-only: the plan says the bench is the primary evidence.
- `/tmp/bench_source /tmp/qcc_big.c 20`:
  - `rounds=20 cpu=0.732s peak_rss=183980kB`
  - no `unexpected logical size` (identity mapping held for the clean file)
  - 183980 kB peak against a 5.3 MB file ≈ 34x file size for one Source
    lifecycle (steady maps ~16n plus the ~17n transient stage buffers of the
    old two-pass translate, plus reader overhead).

## After

Measured on 2026-12-24 after Tasks 2-5 (same `/tmp/qcc_big.c`, same commands,
same `/tmp/bench_source.c` rebuilt against the new `src/source.c`):

- `./qcc /tmp/qcc_big.c -o /tmp/qcc_big_bin` under `/usr/bin/time -v` (quiet
  CPU):
  - peak RSS: **691700 kB** (-88232 kB, -11% vs baseline)
  - wall: 5.45 s (baseline 5.44 s — unchanged)
  - exit status 1, same qcc-internal `out of memory` at line 8193 with
    byte-identical diagnostics: the compiler's own arena limit is untouched
    by this change, exactly as before.
- `/tmp/bench_source /tmp/qcc_big.c 20`:
  - `rounds=20 cpu=0.071s peak_rss=8172kB`
  - no `unexpected logical size` (the clean file now takes the borrow path:
    `logical` aliases `contents`, no second copy)
  - 8172 kB peak against a 5.3 MB file ≈ 1.5x file size for one Source
    lifecycle. The dominant residual is `line_starts` (150001 entries x 8 B
    ≈ 1.1 MB, unchanged by design) plus the borrowed contents buffer and
    program overhead.

## Before/after

| measurement | before | after | change |
| --- | --- | --- | --- |
| bench peak RSS (VmHWM, 20 rounds) | 183980 kB | 8172 kB | **-95.6% (22.5x)** |
| bench cpu (20 rounds) | 0.732 s | 0.071 s | 10.3x faster |
| bench peak RSS vs file size | ~34x | ~1.5x | borrow path, no stage buffers |
| qcc peak RSS (time -v) | 779932 kB | 691700 kB | -11% |
| qcc wall | 5.44 s | 5.45 s | unchanged |
| qcc exit + diagnostics | OOM at 8193, exit 1 | OOM at 8193, exit 1 | identical |

## Differential verification (old vs new)

To mechanically prove "byte-identical diagnostics" (the plan's non-goal
of zero observable behavior change), the old implementation was extracted
from the pre-change commit (`git show 3bdd7b2:src/source.c` plus its
header) and compiled standalone as `/tmp/old_source.c` against
`/tmp/oldinc/qcc/source.h`. Two textually parallel harnesses,
`/tmp/diff_old.c` and `/tmp/diff_new.c`, differ only in the span lookup
line (`s->phys_start[j], s->phys_end[j]` vs
`source_phys_start(s,j), source_phys_end(s,j)`); both print the source
tag, input bytes, `size`, `logical_size`, logical bytes, spans
`j=0..logical_size` (including the sentinel), and `line_count` +
`line_starts`.

Inputs: 50 hand-listed edge cases (empty, LF, CR, CRLF, mixed, backslash
splice — lone, CRLF, repeated, trailing, incomplete — trigraphs single,
incomplete, greedy, multiple, at EOF, NUL-inclusive, `int x;\\r\\nint
y;\\n`, etc.) plus 200000 deterministic random cases (lengths 0..48,
alphabet `{a, ?, \\, \\r, \\n, =, /, #, \\0, b}`, LCG seed 12345).

Result: 200049 lines per side, `diff -q` reports no difference — OLD and
NEW are byte-identical across logical bytes, spans (sentinel included),
and the line index. `git rev-parse HEAD` at the time:
`8f794ff730468a31b806942fe4aaa964f1c07865`.

The same ground truth settled two reviewer findings' pins:
- `a\\` (2 bytes) -> size 2, logical_size 3, logical `61 5c 0a`,
  spans `0/1 1/2 2/2 2/2`, line_starts `0` (backslash-at-EOF edge case,
  pinned in `tests/test_source.c`).
- `??` (2 bytes) -> size 2, logical_size 3, logical `3f 3f 0a`,
  spans `0/1 1/2 2/2 2/2`, line_starts `0` (lone-trigraph edge case,
  pinned in `tests/test_source.c`).

The reviewer's suggested `logical_size==2` for the backslash case was
off by one; the old-side ground truth (and the new code) give 3, which is
what the added test asserts.
