# Tests

basic unit testing framework, dont need anything fancy simple gets the job done

## End-to-end C programs

Run `make e2e` from the repository root with Python 3 and the host link
driver on PATH (`clang`/`clang-cl` on Windows, `cc` on Linux). When GCC is
available the runner also compares each positive `tests/e2e/*.c` program
against GCC in C99 mode; Windows runs execute the focused native-backend
subset directly. It compares exit status and standard output. The separate
rejection test expects `reject_global_init.c` to fail compilation without
leaving an executable.

Add standalone programs with deterministic output and defined behavior.
Prefer returning zero on success and a small nonzero value on failure.
Keep shared declarations in headers alongside the fixtures.

Coverage includes integer arithmetic and conversions, expression evaluation,
scope, recursion, stack arguments, variadic calls, conditional preprocessing,
include guards, pointer aliasing, dynamic storage, sorting, searching and a
prime sieve. ELF thread-local storage is covered by `x86_pthread_tls.c` and
GNU extended inline `asm` by `inline_asm.c`. The array and record size tests
exercise type handling through `sizeof`. The algorithms use heap storage
because qcc does not yet lower local aggregate variables.

## Unit probes

`make unit` builds and runs the standalone `tests/test_*.c` probes listed in
`UNIT_PROBES` in `Makefile`. The x86-64 backend probes cover ABI, encoding,
object serialization, lowering and inline-asm helper assembly
(`test_x86_asm`). `test_x86_asm` uses POSIX-only headers (`<unistd.h>`), so
it is built and run on POSIX hosts only; the Windows unit list in
`Makefile.windows` omits it until the probe is made portable (the
`src/x86_asm.c` module itself is still compiled into `qcc.exe` on Windows).
