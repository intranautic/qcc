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

(to be filled in by Task 6)

Gate: bench peak RSS must drop ≥ 10x vs 183980 kB, else stop and investigate.
