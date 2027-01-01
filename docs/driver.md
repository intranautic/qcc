# Driver modes and toolchain

`qcc` compiles each checked C translation unit through lower-level IR, SSA
construction/verification and optimization, then lowers it directly to a
native x86-64 relocatable object (ELF64 or COFF64). Linking is delegated to the
selected host linker driver (`clang`/`clang-cl` on Windows, `cc` on SysV, or a
mingw cross driver).

The native pipeline is:

```
scan -> preprocess -> classify/literal conversion -> parse -> semantics
     -> AST lowering -> CFG + SSA verify -> optimize
     -> CFG sort + SSA verify -> native x86-64 lowering -> ELF64/COFF64 object
     -> linker driver
```

## Modes

* default (no `-c`, `-S`, `-E`, dump or syntax-only flag): compile inputs and
  link an executable (default `a.out`; `-o FILE` chooses the output). Multiple
  source inputs are compiled independently to objects and linked once in
  input order.
* `-c`: write a native object file (`-o FILE` or `<basename>.o`).
* `-S`: rejected; the native backend emits objects directly. Use `-c`.
* `-j N` / `--jobs N`: compile up to `N` translation units in parallel worker
  processes (default 1). The parent waits for all inputs, then links objects
  in original input order; final status follows the same first-failure /
  `-pass-exit-codes` rules as sequential compilation. `-jN` and `--jobs=N`
  are also accepted.
* `-E`: print the preprocessed token stream (`-o FILE` redirects it).
* `-fsyntax-only`: run through parsing and semantics checking without lowering
  or emitting code.
* `--dump-ast`: print the checked syntax tree after semantics (no lowering).
* `--dump-ir`: print the lowered and optimized IR after `unit_lower()`
  (`-o FILE` redirects it); native lowering has not run.
* `--keep-temps` / `-save-temps`: keep and report temporary directories;
  `-v` traces external commands, `-###` prints the command plan without
  building.

`-I DIR` is repeatable and is searched before the default system directories
(`/usr/local/include`, `/usr/include`, the multiarch include directory when
present, and the host compiler's builtin include directory). Quoted includes
check the including file's directory first; angled includes start at the `-I`
list. A missing header is a located `cannot find include file` error.

## Driver options

`-DNAME[=VALUE]` and `-UNAME` define or undefine command-line macros before
the source file is preprocessed (joined or separate spellings, applied in
command-line order). `-include FILE` and `-imacros FILE` force-include a file
or process only its macro definitions. Header lookup follows GCC order:
quoted include directory, `-iquote`, `-I`, `-isystem`, standard system
directories (unless `-nostdinc`), then `-idirafter`. `-l`/`-L`, `-pthread`,
`-static`, `-shared`, `-pie`, `-rdynamic`, `-nostdlib`, `-nostartfiles`,
`-nodefaultlibs`, `-Wl,...` and `-Xlinker` are forwarded to the link command
in input order. `-time` and `-pass-exit-codes` control timing output and exit
status aggregation.
`-fdiagnostics-show-caret`/`-fno-diagnostics-show-caret` and
`-fdiagnostics-color[=auto|always|never]` configure native diagnostic
rendering (see [diagnostics.md](diagnostics.md)).
`-fstack-protector`, `-fstack-protector-strong`, and
`-fstack-protector-all` insert per-function stack checks against a local
runtime guard helper (strong is the default); `-fno-stack-protector` disables
them. The guards are emitted as local functions in each object by
`runtime.c`, so multi-source links need no shared runtime object.
`-O0`/`-O1`/`-O2`/`-O3`/`-Os`/`-Ofast` are accepted by the native pipeline
(the optimizer currently runs its default pass list regardless of level).

GCC-specific frontend or pipeline options (C++/assembly inputs, other
standards, `-Wp`, `-Xpreprocessor`, `-pipe`, `-specs=`, `--sysroot=`,
`-g`/`-f`/`-m`/`-W` families, etc.) select the installed `gcc` for the whole
command; QCC AST/IR dumps require native mode. Run `qcc -h` for a short help
summary, `qcc --help` for the complete option list, or `qcc` with no arguments
for the short help dialog.

## Toolchain and temporary files

The driver lowers directly into an in-memory `X86Object` and writes it to a
temporary path beside the output before an atomic rename; linking wraps the
linker invocation with an adjacent temporary output as well. Multi-source
builds create a private temporary directory under `$TMPDIR` (falling back to
`/tmp` on POSIX) for intermediate objects and remove it on completion unless
`--keep-temps` is set. Tools run without a shell through `tool_run()`
(`fork` + `execvp`, or `_spawnvp` on Windows).

Linker selection lives in `tool_link_driver()`: `QCC_LD` then `QCC_CC`
override; Windows targets use `clang` when available (falling back to
`clang-cl`) on Windows hosts and `x86_64-w64-mingw32-gcc` on POSIX hosts; SysV
targets use `cc`. Link objects are passed with `-o` and `ld_args` keep their
input-order positions; `-latomic` is only added for non-Windows targets. A
missing tool is reported as
`qcc: error: cannot run '<tool>': <reason>` and failed runs leave no output
artifact.

## Supported subset

The native end-to-end path currently lowers:

* prototyped functions, direct calls, recursion, function pointers and
  variadic calls (`va_start`/`va_arg`/`va_end` are lowered to register-save
  area access);
* scalar integer types including `long long`, (`un`)signed and `_Bool`,
  enums, and `float`/`double` arithmetic and literals (unsigned FP compares
  are not yet lowered);
* pointers, address-of/deref, pointer arithmetic, arrays and multidimensional
  arrays, string/wide-string literals, structs/unions, bitfields,
  designated initializers and aggregate assignment/pass/return through the
  frontend;
* typedefs, global and automatic/static storage, casts and usual
  arithmetic/compound-assignment/inc-dec conversion semantics;
* blocks, `if`, `while`, `for`, `do`, `switch`/`case`/`default`, labels and
  `goto`, `break`, `continue`, `return` and expression statements.

Known native-backend gaps: TLS on COFF64 targets (ELF64 supports the
local-exec model only), unsigned floating-point comparisons and PIC/PIE
output are rejected or not yet supported. GNU extended inline `asm` is
lowered to module-local helper bodies and assembled into `.text`. `-latomic`
is linked on non-Windows targets for frontend atomic lowering; Windows links
omit it.
Variable-length arrays, `long double` constants/conversions beyond the target
profile, and other constructs outside the subset produce frontend/lowering
diagnostics; resolved system headers can still fail in the checker when they
use unsupported constructs.
