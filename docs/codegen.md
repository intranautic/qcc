# Native x86-64 code generation

`qcc` lowers LLIR directly to relocatable x86-64 object files; there is no
external assembler or intermediate IL backend. The relevant modules are:

| Module | Responsibility |
| --- | --- |
| `x86_abi.c` | SysV and Win64 argument/return locations, frame layout and call-clobbered sets |
| `x86_encode.c` | x86-64 instruction encoding and relocation records |
| `x86_lower.c` | LLIR-to-machine-code lowering into an in-memory `X86Object` |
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
* direct and indirect calls, including SysV/Win64 argument classification for
  supported scalar types;
* exported/local data objects, blobs and pointer patches;
* local helper functions emitted as ordinary functions.

Known lowering gaps (diagnosed as errors or link-time gaps): variadic
`VASTART`/`VAEND`/`VAARG`, TLS objects, module inline-asm helpers (GNU
extended `asm`), x86 fence/timestamp builtins (`__rdtsc`, `_mm_*` helpers),
unsigned floating-point comparisons, and PIC/PIE code. `-S` is therefore
rejected: the driver emits object files directly (`-c`).

## Runtime helpers

After optimization the driver calls `runtime_add_helpers()`. If the module
calls any stack-protector hook inserted by lowering, local (non-exported)
definitions of `__qcc_stack_chk_guard_init`, `__qcc_stack_chk_guard` and
`__stack_chk_fail` are appended in IR before lowering. The guard hooks use a
non-zero constant canary because the baseline backend has no TLS access; the
failure hook calls `abort`. Local symbols let every object in a multi-source
link carry its own helpers without collisions.

## Object writing and linking

`x86_object_write()` validates the object and writes an ELF64 relocatable or a
COFF64 object. The driver writes to an adjacent temporary path and commits
atomically. Linking is performed by an external driver (`src/toolchain.c`):
`clang` (with `clang-cl` fallback) on Windows, `cc` on SysV hosts, or
`x86_64-w64-mingw32-gcc` for cross-Windows links from POSIX. `QCC_LD` (then
`QCC_CC`) overrides the selected driver. Executables link object files plus
`ld_args` in order; non-Windows links add `-latomic` and `-no-pie` (unless a
PIC link mode was requested). Windows links do not add `-latomic`.
