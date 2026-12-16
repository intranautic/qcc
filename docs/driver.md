# Driver modes and toolchain

`qcc` compiles a checked C translation unit through the low-level IR and SSA
passes into QBE IL, then delegates assembly and linking to `qbe` and `cc`.

## Modes

* no mode flag and no `-o`: print the AST dump (unchanged default)
* `-o FILE`: link an executable at `FILE`
* `-S`: write assembly (`-o FILE` or `<basename>.s`)
* `-c`: write an object file (`-o FILE` or `<basename>.o`)
* `-E`: print the preprocessed token stream (`-o FILE` redirects it)
* `--dump-ir`: print lowered IR (`-o FILE` redirects it)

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
`-static`, `-shared`, `-pie`, `-rdynamic`, `-nostdlib`, `-nostartfiles`, and
`-nodefaultlibs` are forwarded to the link command in input order.

## Toolchain and temporary files

The driver writes IL and assembly under a private `mkdtemp` directory beneath
`$TMPDIR` (falling back to `/tmp`). It runs `qbe -t amd64_sysv -o <asm> <il>`,
then `cc -c <asm> -o <obj>` for `-c` or `cc <asm> -o <exe>` for linking, using
`fork` + `execvp` without a shell. `--keep-temps` keeps the temporary directory;
otherwise it is removed on completion. A missing tool is reported as
`qcc: error: cannot run '<tool>': <reason>` and failed runs leave no output
artifact.

## Supported subset

The end-to-end path currently supports prototyped functions and calls, scalar
integer types including `long long` and unsigned variants, pointers and
address-of/deref, global and automatic/static storage, casts, blocks, `if`,
`while`, `for`, `do`, `switch`/`case`/`default`, labels and `goto`, `break`,
`continue`, `return` and expression statements. String literals and calls to
declared external functions such as `puts` are supported. Floating point,
aggregates, arrays, typedefs, variadics, VLA and inline assembly remain in the
frontend/backend gap list. Resolved system headers still fail in the checker
when they use constructs outside the supported subset.
