# Native x86-64 code generation

`qcc` lowers LLIR directly to relocatable x86-64 object files; there is no
external assembler or intermediate IL backend. The relevant modules are:

| Module | Responsibility |
| --- | --- |
| `x86_abi.c` | SysV and Win64 argument/return locations, frame layout and call-clobbered sets |
| `x86_encode.c` | x86-64 instruction encoding and relocation records |
| `x86_lower.c` | LLIR-to-machine-code lowering into an in-memory `X86Object` |
| `x86_asm.c` | AT&T-syntax assembler for frontend-generated inline-asm helper bodies |
| `x86_object.c` | ELF64 and COFF64 object serialization (`x86_object_write`) |
| `runtime.c` | Local IR definitions for referenced compiler runtime helpers |

## Lowering (`x86_lower_module`)

`x86_lower_module(module, target, &error)` selects ELF64/SysV for
`target_x86_64_linux()` and COFF64/Win64 for `target_x86_64_windows()`. Every
IR temporary gets a fixed stack slot; there is no register allocator or
unwind/PIC machinery yet.

Current lowering supports:

* scalar integer and `float`/`double` arithmetic, comparisons, conversions;
* loads/stores, `ALLOC`, `COPY`, `PHI`, `SELECT` and control flow;
* direct, indirect and variadic calls with SysV/Win64 argument classification
  for supported scalar types; variadic functions get a register-save-area
  prologue and lower `VASTART`/`VAEND`/`VAARG`;
* exported/local data objects, blobs and pointer patches; mutable blobs are
  emitted into `.data` instead of `.rodata`;
* ELF64 local-exec TLS objects (see below); COFF64 targets reject TLS;
* local helper functions emitted as ordinary functions;
* module inline-asm helpers assembled by `x86_asm.c` and appended to `.text`.

## Local-exec TLS (ELF64)

`_Thread_local`/`__thread` data objects lower to `.tdata` (initialized or
patched) and `.tbss` (all-zero) sections with `STT_TLS` symbols, and every
address materialization uses the local-exec model: `mov dst, fs:0` followed by
`lea dst, [dst + sym@tpoff]`, producing `R_X86_64_TPOFF32` relocations.
Limitations: the model is ELF64-only (`amd64_sysv`); COFF64 targets reject
thread-local data and access with a diagnostic; only 64-bit address loads are
supported; there is no initial-exec/general-dynamic lowering and no TLS
relocation forms beyond `TPOFF32`.

## Inline-asm helper assembly

The frontend lowers each GNU extended `asm` statement into a module-local
helper function body (AT&T template, operands marshalled through stack slots
and registers). `x86_assemble_helpers_at()` assembles those bodies and appends
them to `.text` after lowered code. The assembler covers a common instruction
subset (`mov`/`movzx`/`movsx`, `lea`, integer ALU, `test`, `imul`, `mul`/`div`
/`not`/`neg`, `inc`/`dec`, shifts, `xchg`, `push`/`pop`, `ret`, `cqo`/`cdq`,
`nop`, `leave`, conditional and unconditional jumps, `call`, `setcc` and SSE
ops) plus the `.text`, `.local`, `.globl`/`.global` and `.type` directives;
anything else is rejected with a located parse or encoding error before the
object is mutated. Internal labels resolve locally; references to external
symbols become undefined symbols with PC32/ABS64 relocations.

Known lowering gaps (diagnosed as errors or link-time gaps): TLS on COFF64
targets, unsigned floating-point comparisons, and PIC/PIE code. `-S` is
therefore rejected: the driver emits object files directly (`-c`).

## Runtime helpers

After optimization the driver calls `runtime_add_helpers()`. If the module
calls any stack-protector hook inserted by lowering, local (non-exported)
definitions of `__qcc_stack_chk_guard_init`, `__qcc_stack_chk_guard` and
`__stack_chk_fail` are appended in IR before lowering. The guard hooks use a
non-zero constant canary per object; switching to a TLS-backed random cookie
remains roadmap work. The failure hook calls `abort`. Local symbols let every
object in a multi-source link carry its own helpers without collisions.

## Object writing and linking

`x86_object_write()` validates the object and writes an ELF64 relocatable or a
COFF64 object. The driver writes to an adjacent temporary path and commits
atomically. Linking is performed by an external driver (`src/toolchain.c`):
`clang` (with `clang-cl` fallback) on Windows, `cc` on SysV hosts, or
`x86_64-w64-mingw32-gcc` for cross-Windows links from POSIX. `QCC_LD` (then
`QCC_CC`) overrides the selected driver. Executables link object files plus
`ld_args` in order; non-Windows links add `-latomic` and `-no-pie` (unless a
PIC link mode was requested). Windows links do not add `-latomic`.
