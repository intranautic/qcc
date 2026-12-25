# Driver modes and toolchain

`qcc` compiles each checked C translation unit through lower-level IR, SSA
construction/verification, optimization and register placement into QBE IL,
then delegates assembly and linking to `qbe` and `cc`.

The native pipeline is:

```
scan -> preprocess -> classify/literal conversion -> parse -> semantics
     -> AST lowering -> CFG + SSA verify -> optimize
     -> CFG sort + SSA verify -> register placement + copy erasure
     -> QBE IL -> qbe (amd64_sysv) -> cc
```

## Modes

* default (no `-c`, `-S`, `-E`, dump or syntax-only flag): compile inputs and
  link an executable (default `a.out`; `-o FILE` chooses the output). Multiple
  source inputs are compiled independently to objects and linked once in
  input order.
* `-c`: write an object file (`-o FILE` or `<basename>.o`).
* `-S`: write assembly (`-o FILE` or `<basename>.s`).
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
  (`-o FILE` redirects it); register placement and QBE emission have not run.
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
in input order. `-Wa,...`/`-Xassembler` pass assembler arguments through
`cc`; `-B DIR` selects QBE/prefix search paths; `-time` and
`-pass-exit-codes` control timing output and exit status aggregation.
`-fdiagnostics-show-caret`/`-fno-diagnostics-show-caret` and
`-fdiagnostics-color[=auto|always|never]` configure native diagnostic
rendering (see [diagnostics.md](diagnostics.md)).
`-fstack-protector`, `-fstack-protector-strong`, and
`-fstack-protector-all` emit per-function stack checks against the Linux
runtime loader's `%fs:0x28` canary (strong is the default in native mode);
`-fno-stack-protector` disables them. The compiler driver appends a small
local helper routine to the generated assembly that reads the runtime canary
from TLS without changing QBE.

GCC-specific frontend or pipeline options (C++/assembly inputs, other
standards, `-Wp`, `-Xpreprocessor`, `-pipe`, `-specs=`, `--sysroot=`,
`-g`/`-f`/`-m`/`-O`/`-W` families, etc.) select the installed `gcc` for the
whole command; QCC AST/IR dumps require native mode. Run `qcc -h` for a short
help summary, `qcc --help` for the complete option list, or `qcc` with no
arguments for the short help dialog.

## Toolchain and temporary files

The driver writes IL as `<stem>.ssa` and assembly as `<stem>.s` under a
private `mkdtemp` directory beneath `$TMPDIR` (falling back to `/tmp`). It
runs `qbe -t amd64_sysv -o <asm> <il>`, then `cc -c <asm> -o <obj>` for `-c`
or `cc <asm> -o <exe>` for linking, using `fork` + `execvp` without a shell.
Register placement is finalized before emitting the IL; the placement is freed
after emission. `--keep-temps` keeps the temporary directory; otherwise it is
removed on completion. A missing tool is reported as
`qcc: error: cannot run '<tool>': <reason>` and failed runs leave no output
artifact.

## Supported subset

The native end-to-end path currently supports:

* prototyped functions, calls, recursion, function pointers and variadic
  functions/`stdarg` (`va_start`, `va_arg`, `va_end`);
* scalar integer types including `long long`, (`un`)signed and `_Bool`,
  enums, and `float`/`double` arithmetic and literals;
* pointers, address-of/deref, pointer arithmetic, arrays and multidimensional
  arrays, string and wide-string literals, structs/unions, bitfields,
  designated initializers and aggregate assignment/pass/return;
* typedefs, global and automatic/static storage, `_Thread_local`/`__thread`
  TLS, casts and usual arithmetic/compound-assignment/inc-dec conversion
  semantics;
* blocks, `if`, `while`, `for`, `do`, `switch`/`case`/`default`, labels and
  `goto`, `break`, `continue`, `return` and expression statements;
* C11 atomics (`stdatomic.h`, `_Atomic`, atomic builtins) lowered to direct
  operations/CAS loops or libatomic calls (the driver adds `-latomic` when
  linking), plus pthread usage when `-pthread` is supplied.

GNU extended inline `asm` statements (GCC/Clang template, output/input
operands, register/memory/immediate/matching constraints, symbolic operand
names and clobber lists) are lowered to local assembly helpers appended by the
driver. Variable-length arrays, `long double` constants/conversions beyond
the target profile, and other constructs outside the subset produce
frontend/lowering diagnostics; resolved system headers can still fail in the
checker when they use unsupported constructs.
