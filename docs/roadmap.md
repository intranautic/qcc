# Roadmap: from native backend to full toolchain

qcc is no longer a frontend that hands LLIR to QBE. It owns its x86-64 backend
and emits ELF64 and COFF64 relocatable objects directly. This document defines
the work required for qcc to stand on its own as a C99 compiler toolchain on
Linux x86-64 (System V ABI) and Windows x86-64 (Microsoft x64 ABI).

The roadmap is ordered by dependency. Each milestone has an exit condition that
can be checked from the repository, not a list of aspirational features.

## Current baseline

Implemented and verified on Windows:

- Frontend through lowering, SSA, verification, and optimization passes.
- Native x86-64 instruction encoder, ABI classifier, LLIR lowerer, and
  ELF64/COFF64 object writer.
- Direct object emission for `-c` and multi-source compile/link.
- Core integer and scalar floating-point operations, loads/stores, branches,
  calls (direct, indirect, and variadic), globals, data, blobs, patches, and
  PHI edges.
- Variadic calls and `va_start`/`va_arg`/`va_end` lowering on Win64 and
  System V, including register-save areas.
- ELF64 local-exec TLS objects: `.tdata`/`.tbss` sections, `STT_TLS` symbols
  and `R_X86_64_TPOFF32` relocations with `fs:0`-relative access.
- GNU extended inline-asm helpers: frontend lowering to module-local helper
  bodies plus the `x86_asm.c` AT&T-syntax assembler appended to `.text`.
- Windows SDK/MSVC/clang header discovery and Windows predefined macros.
- Stack-protector runtime helpers and x86 fence/`rdtsc` intrinsic helpers.
- Native link-driver selection through `QCC_LD`/`QCC_CC` and platform defaults.
- QBE source, build steps, submodule, scripts, and tests removed.

Known gaps, in rough dependency order:

- The lowerer uses fixed stack slots for temporaries; the existing
  color-based `regalloc` result is not yet turned into a physical allocation.
- No unwind metadata, no PIC/PIE, no unsigned floating-point comparison, and
  `-S` is rejected. TLS is local-exec only and ELF64-only (no COFF64 TLS, no
  initial-exec/general-dynamic). Inline assembly covers frontend-generated
  GNU `asm` helper bodies, not MSVC `asm` or arbitrary module-level assembly.
- No aggregate (by-value struct/union) ABI classification beyond the current
  scalar LLIR model.
- No debug information or runtime library beyond local stack-protector helpers.
- Linux System V execution tests have not run in this workspace.

## Milestone 0: Lock the native baseline

Goal: make the current backend the only supported path and make its behavior
repeatable on both hosts.

- [ ] Land the QBE removal and native backend as the baseline commit.
- [ ] Run the full unit and end-to-end suites on Linux x86-64, not only Windows.
- [ ] Add CI jobs for Linux and Windows that build, run unit probes, run E2E,
      and reject any QBE artifact or external assembler invocation in the
      backend.
- [ ] Make every object deterministic: no timestamps, stable symbol/string
      table ordering, stable section order.
- [ ] Document exactly which C constructs and ABI cases the current backend
      supports; keep the unsupported list in one place.

Exit condition: clean CI on Linux and Windows with the same test pass set, and
no code path that invokes QBE, `as`, or an external assembler. The linker
driver remains the only external post-codegen tool.

## Milestone 1: Correct x86-64 code generation and ABI

Goal: generate correct, efficient code for the full LLIR value model on both
ABIs.

### Physical register allocation and frames

- [ ] Turn the existing SSA liveness/coalescing/coloring pass into a physical
      allocator or add a backend pass that consumes it.
- [ ] Model fixed registers (return values, call arguments, `rax`/`rdx` for
      division, `rcx` for variable shifts) and caller-clobbered sets at calls.
- [ ] Implement spill/reload selection with cost estimates, spill slots in the
      frame, and rematerialization where cheap.
- [ ] Respect callee-saved GPR and XMM registers, including saving/restoring
      only those actually used.
- [ ] Produce a complete frame layout: incoming stack arguments, local slots,
      outgoing call area, alignment, and Win64 shadow space.
- [ ] Add stack probes for large frames on Windows; respect the System V red
      zone for leaf functions and 16-byte call-site alignment.
- [ ] Make stack-protector helpers use a real random cookie (TLS/`__security_cookie`
      equivalent) rather than the current fixed canary.

### Instruction selection coverage

- [ ] All integer widths (8/16/32/64-bit) and signed/unsigned arithmetic,
      comparisons, extensions, truncations, and division/remainder.
- [ ] Complete scalar IEEE-754 operations: unordered/NaN comparisons,
      signed/unsigned integer conversions, float/double conversions, and
      correct condition-code handling.
- [ ] Atomic operations and fences, including libatomic-free lowering for
      supported widths.
- [ ] Bit operations, rotate, count-leading/trailing-zero helpers, and
      switch/jump-table lowering where profitable.
- [ ] Long double policy per target (x87 or same as double), `_Bool`, and
      character/short promotions.
- [ ] Complete inline-assembly coverage: the backend now assembles
      frontend-generated GNU extended `asm` helper bodies (AT&T instruction
      subset via `x86_asm.c`); extend instruction/directive coverage or keep
      rejecting unsupported templates and MSVC `asm` with precise diagnostics
      (including system headers).

### Aggregates, variadics, and ABI edges

- [ ] System V and Win64 aggregate argument/return classification for structs
      and unions (registers + memory, hidden return pointer, register pairing).
- [ ] By-value aggregate copies, returns, and nested calls; zero/sign extension
      of small integer fields.
- [ ] Complete `va_list` support: `va_copy`, alignment, float/int promotion,
      overflow-argument area, and long double/wide values where applicable.
- [ ] Foreign-function interop tests against clang/MSVC on Windows and
      GCC/clang on Linux for every ABI class.

### Unwind, debug, PIC, and TLS

- [ ] System V DWARF CFI (`.eh_frame`) sufficient for exceptions, debuggers, and
      stack unwinding through qcc frames.
- [ ] Win64 `.pdata`/`.xdata` unwind records for leaf and non-leaf functions,
      including stack allocation and callee-saved register saves.
- [ ] DWARF debug line/type info on ELF and CodeView/PDB-compatible debug info
      on COFF (at minimum line tables and function boundaries).
- [ ] Position-independent code and PIE support on ELF; RIP-relative addressing
      modes and GOT/PLT relocations.
- [ ] TLS: extend ELF local-exec support (landed) with initial-exec and
      general-dynamic models, and add TLS callbacks or TLS directory models
      on Windows.
- [ ] Relocation kinds required by the above: PC-relative 32, absolute 64,
      section-relative, GOT/PLT, TLS, and COFF section/image-base forms.

Exit condition: differential ABI tests pass against a native compiler; qcc
objects link and run for every supported scalar/aggregate/variadic case;
unwinders can walk qcc frames; PIC/PIE executables and shared objects work on
Linux; TLS read/write tests pass on both targets.

## Milestone 2: Drivers, objects, and runtime

Goal: make qcc usable as a complete compiler driver, not just an object
producer.

### Object writer completeness

- [ ] Weak/linkonce/COMDAT symbols, common symbols, section groups, symbol
      visibility, and archive (`.a`/`.lib`) generation.
- [ ] Full relocation coverage and correct addends for every emitted mode.
- [ ] Remaining object sections: read-only data, writable data, BSS and ELF
      thread-local sections (`.tdata`/`.tbss`) are done; init/fini arrays,
      constructor/destructor attributes, and COFF TLS remain.
- [ ] COFF import libraries/export tables as needed for Windows DLLs; ELF
      dynamic symbol/`.dynsym` inputs handled by the linker step.
- [ ] Address-size and large-model limits checked with diagnostics instead of
      silent truncation.

### Driver and linker contract

- [ ] Restore `-S` with a real x86-64 text assembly printer from machine IR
      (not a QBE remnant), or formally remove the option from the documented
      interface and tests. The printer must cover every instruction the encoder
      can emit.
- [ ] Complete mode/flag behavior: `-E`, `-c`, `-S`, `-o`, `-I`, `-D`, `-U`,
      `-L`, `-l`, `-Wl`, `-Xlinker`, `-shared`, `-static`, `-pie`, `-fPIC`,
      `-fno-pic`, `-pthread`, response files (`@file`), and argument ordering.
- [ ] Link-driver adapters with capability-based flag generation:
      clang/gcc-style on POSIX and clang on Windows; `lld-link`/`link.exe`
      directly where needed. Never pass System V flags to MSVC linkers.
- [ ] Windows link details: subsystem selection, entry point, default
      libraries, stack reserve/commit, import libraries, and `/DEBUG` or
      `/DYNAMICBASE` policy.
- [ ] Linux link details: dynamic loader, PIE/non-PIE defaults, static linking,
      `--as-needed`, rpath, and compiler runtime library ordering.
- [ ] Archive/link inputs: accept `.o`, `.obj`, `.a`, `.lib`, and object files
      produced by other compilers where ABI-compatible.
- [ ] Cross-compilation: explicit target/sysroot selection with no host-tool
      leakage; clear diagnostics when a cross linker or sysroot is missing.
- [ ] Install layout and `qcc --print-*`/version queries, prefix relocation,
      and parallel compilation (`-j`) consistent across hosts.

### Runtime and C library boundary

- [ ] Provide `libqccrt` (or object members) for stack protector, compiler
      helpers (128-bit multiply/divide, soft integer helpers, atomics,
      `memcpy`/`memmove`/`memset` if not provided by libc), and startup glue.
- [ ] Define hosted vs freestanding modes. Hosted builds link the platform C
      runtime; freestanding builds emit no libc calls unless requested.
- [ ] Linux runtime matrix: glibc and musl sysroots, dynamic and static.
- [ ] Windows runtime matrix: UCRT/MSVC CRT through clang or MinGW-w64 when
      installed; no dependency on a Unix shell.
- [ ] `QCC_SYSROOT`, `-isystem`, `-sysroot`, and `--target` behavior documented
      and tested against real system headers, not toy headers.
- [ ] Avoid host-ABI assumptions in compiler-emitted code; all target constants
      come from the target profile.

Exit condition: qcc can preprocess, compile, emit assembly, produce relocatable
objects, link executables and shared libraries, and emit/consume archives on
both Linux and Windows without QBE or an integrated assembler. A minimal
runtime library ships with installs.

## Milestone 3: C99 conformance and real-world code

Goal: compile standard C99 and common GNU/MSVC extensions required by system
headers and real projects.

- [ ] Finish C99 language coverage: VLAs, flexible array members, designated
      initializers, compound literals, bitfields, anonymous structs/unions,
      `_Complex`, `_Bool`, wide/char16/char32 strings, `restrict`, inline
      linkage, tentative definitions, local statics, `_Pragma`, line markers,
      trigraph/digraph handling, and all integer constant-expression rules.
- [ ] Implement or explicitly reject every non-standard construct used by
      supported system headers (`__attribute__`, `typeof`, statement
      expressions, `__extension__`, `__builtin_*`, MSVC `__declspec`,
      calling-convention keywords, `#pragma pack/once/comment`)
      with target-aware behavior.
- [ ] Make predefines target-owned and complete: `__STDC_*`, architecture and
      OS macros, size/format macros, and compiler-identity macros required by
      system headers.
- [ ] Improve diagnostics: expected token sets, notes, caret ranges, and
      warning flags (`-Wall`, `-Wextra`, `-Werror`) without false positives
      that break system headers.
- [ ] Self-hosting: qcc builds itself through stage 1, stage 2, and stage 3
      on Linux and Windows with identical stage-2/stage-3 objects; bootstrap
      scripts run in CI.
- [ ] Real-world targets: SQLite and Lua compile and pass their test suites;
      add more C projects as coverage grows.
- [ ] Regression corpus from Csmith, c-testsuite, and compiler test suites;
      every crash reduced to a tracked test.

Exit condition: stage-2/stage-3 self-host passes on both host OSes; SQLite and
Lua build and run; a documented C99 feature matrix has no silently unsupported
items.

## Milestone 4: Optimizer maturity and code quality

Goal: predictable, verified optimization and competitive code quality.

- [ ] Separate correctness-critical passes from optional optimization tiers;
      every pass preserves IR verification and has regression tests.
- [ ] Strengthen scalar optimization: constant propagation, GVN/CSE, DCE,
      copy propagation, SROA, loop-invariant code motion, strength reduction,
      loop unrolling/vectorization only where verified.
- [ ] Interprocedural work: inlining budgets, dead-function/global elimination,
      internal linkage and visibility propagation, argument promotion.
- [ ] Codegen quality: register pressure handling, instruction combining,
      constant materialization, addressing-mode folding, tail calls,
      stack-slot reuse, peepholes over machine IR.
- [ ] Correct debug-mode codegen (`-O0`) and optimization-level semantics:
      `-O0`, `-O1`, `-O2`, `-O3`, `-Os`, `-Ofast` have defined pass pipelines.
- [ ] Performance tracking on a benchmark subset with reproducible numbers.
- [ ] Optional PGO/LTO only after baseline quality and debug info are stable.

Exit condition: all optimization levels pass the same conformance and ABI
suites; self-host stage-2/stage-3 remains identical; benchmark numbers are
published per release.

## Milestone 5: Testing, fuzzing, and releases

Goal: make regressions hard to introduce and releases boring.

- [ ] Unit probes for every new module and data structure; E2E tests grouped by
      host target and required tools with explicit skip reasons.
- [ ] Differential testing against clang/MSVC on Windows and GCC/clang on
      Linux for C semantics, ABI interop, diagnostics, and code size.
- [ ] Continuous fuzzing: Csmith and grammar/IR fuzzing; every failure stored
      as a minimized fixture. Sanitizer builds of qcc run in CI.
- [ ] Cross-OS CI: Linux and Windows jobs for build, unit, E2E, self-host,
      sanitizer, and fuzz smoke; nightly extended Csmith runs.
- [ ] Release process: signed/checksummed artifacts, installers or archives,
      MSI/zip or tar, versioned release notes, and a support matrix.
- [ ] Security/quality hygiene: bounds-checked parsers and object writers,
      fail-closed error paths, no unchecked integer overflows, and reproducible
      builds.

Exit condition: release artifacts install and compile a documented sample on
a clean machine for each supported host; CI is green and fuzzing runs
continuously.

## Future / retargeting

After the x86-64 ELF64 and COFF64 toolchains are self-hosted and stable:

- [ ] Extract the backend interface into a target-independent machine layer
      with per-target instruction selection, encoder, ABI, and object format.
- [ ] Add additional targets in demand order (for example AArch64 ELF and
      Windows ARM64) with the same conformance suite.
- [ ] Optional integrated assembler or assembler-accepting input mode (`.s`)
      only if it removes a measured toolchain dependency.

## Definition of done for a "fully functioning toolchain"

- `qcc` compiles C99 + supported extensions to native machine code and
  relocatable objects for Linux x86-64 and Windows x64 without QBE, an external
  assembler, or a Unix compatibility layer.
- It links executables and shared libraries using only the selected native
  linker/runtime and the target C library.
- It self-hosts on both targets; stage-2 and stage-3 compare equal.
- Its ABI, unwind metadata, debug information, PIC/PIE, TLS, variadics,
  aggregates, and compiler runtime helpers work against foreign-compiler code.
- Its unit, E2E, conformance, fuzzing, and CI gates run automatically on both
  host platforms.
