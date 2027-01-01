# Correctness fixes — wave 1 deferred items

Branch: `main` (user directive: all work on main, commit/push per fix).

Model for workers: `opencode-go/deepseek-v4.1-flash#high`.

## Status

All three fixes implemented and independently reviewed:

- Fix A — APPROVE_WITH_CONCERNS.  Remaining concerns are native Windows
  alias-path behavior (pre-existing limitation, unverified on this host)
  and a suggested POSIX symlink/hardlink alias test.
- Fix B — APPROVE.  The regression test now also asserts a valid nonempty
  dump is still accepted.
- Fix C — APPROVE_WITH_CONCERNS, resolved in-tree: Fix C section added
  below, phase citations corrected, octal-guard rationale documented,
  wide and chained-append cases added.

Gates on the final tree: `make -s -j4 check` (unit suites + 39 E2E),
`make sanitize-check`, `git diff --check`, focused repro fail→pass per
fix.  `test_literal` was additionally run under ASan/UBSan with the same
flags as `tools/run_sanitize.py`, whose unit inventory omits `test_literal`
(deferred inventory item).  Native Windows verification remains
unavailable on this host.

## Fix A: derived-output input collision (data loss)

Confirmed: `qcc -c -x c input.o` exits 0 and replaces the C source with an
ELF object. Derived outputs must never collide with an input path.

- Files: `src/main.c` (collision check), `tools/run_e2e.py` (regression test).
- Reproducer-first: test must fail on current main (overwrites input), then
  pass after fix. Test asserts nonzero exit, diagnostic, input bytes unchanged.
- Fix shape: effective output target (explicit `-o` or derived via
  `planned_output_path`) is checked against all inputs before any work;
  derived paths for `-c`, `-S`, `-E` (file mode), dump-ir covered; link
  default `a.out` check preserved; stdout modes unaffected; Windows branch
  handled. Diagnostic consistent with existing "output '%s' is also an input
  file".

## Fix B: run_ir checker accepts block-empty function

Confirmed: `tools/run_ir.py:check_ssa` accepts a dump whose first function is
block-empty (`function w $a() {\n}\n`) followed by a valid nonempty function.

- Files: `tools/run_ir.py` (+ its test harness if one exists).
- Reproducer-first: feed check_ssa the dump above, observe accepted, then
  rejected after fix (zero-block function must fail with clear diagnostic).

## Fix C: literal escape folding across concatenation boundary (selfhost)

Confirmed: adjacent string literals are concatenated at spelling level by
`literal_append()`, then `literal_decode_string()` folds escapes greedily
from the joined spelling with no hex range cap, so the ELF magic write
`memcpy(file.data, "\x7f" "ELF", 4)` joined to spelling `"\x7fELF"` and
folded `\x7fE` to 0xfe.  Every object written by the selfhost compiler
carried rodata bytes `fe4c4600` instead of `7f454c46` ("file format not
recognized").

- Files: `src/literal.c` (static `literal_interior_run_open` helper plus a
  guard in `literal_append`), `tests/test_literal.c` (regression cases).
- Reproducer-first: unit test `test_string_concat_escape_boundary` failed on
  the original code (expected 4 decoded units, exit 134) and passes after
  the fix; the rebuilt compiler's `src/x86_object.c` object contains the
  correct magic and selfhost stage1→stage2→stage3 passes.
- Fix shape: when the first literal's accumulated interior ends in an open
  hex escape (hex run reaching the interior end) or an open octal escape
  (backslash plus 1-2 octal digits), the member's leading hex-digit run is
  re-escaped as `\xNN` before the raw append, so the greedy fold terminates
  at the boundary.  Decode folding rules unchanged; wide prefixes and
  chained appends handled; no public API or diagnostic change.

## Gates

Per fix: focused repro fail→pass. Integration after all three: `make -s -j4 check`,
`make sanitize-check`, `git diff --check`, then one commit per fix, push.
