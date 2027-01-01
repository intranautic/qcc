# Quick C Compiler

The Quick C Compiler (qcc) is a retargetable, optimizing and self-hosting
C compiler for the ISO C99 standard written from scratch.

For more information on the internal architecture and implementation of the
compiler, see [docs/readme.md](docs/readme.md) and the end-to-end pipeline in
[docs/architecture.md](docs/architecture.md). The eventual goal of this
project is to be capable of compiling itself (self-hosting) as well as large
scale and relevant code bases such as [sqlite](https://github.com/sqlite/sqlite)
and [lua](https://github.com/lua/lua).

This is a personal project of mine, which in large part implies the fact that
it isnt nearly as robust or mature as a decently capable compiler would be. Keep
in mind that this project is likely riddled with bugs en masse.

## Status

Current status of the project. Update once we have a fully working skeleton
implemented and update this to keep track of progress + todo.

* The native pipeline currently runs lexing/preprocessing, parsing, target
  type checking, literal/constant handling, AST lowering into typed LLIR,
  CFG/SSA construction and verification, machine-independent optimization
  (including loop vectorization/unrolling), virtual-register placement and
  QBE IL emission. A Csmith-backed fuzz suite and self-host/sanitizer targets
  exercise the compiler. See [docs/readme.md](docs/readme.md) for the component
  documentation index.

## Driver

Code generation requires QBE (installed or built below) and the system
`cc` assembler and linker driver. The current target is x86-64 System V.

```sh
./qcc test.c                 # build a.out
./a.out
./qcc -Iinclude -c util.c    # build util.o
./qcc main.c util.o -o app   # link sources, objects and static archives
./qcc -S test.c              # write test.s
./qcc -E test.c              # print preprocessed source
./qcc -fsyntax-only test.c   # check syntax and types
./qcc --dump-ast test.c      # print the syntax tree
./qcc --dump-ir test.c       # print intermediate representation
./qcc --trace-passes --dump-ir test.c  # print IR to stdout and pass traces to stderr
```

Use `-v` to trace external commands and `-save-temps` or `--keep-temps`
to retain intermediates in the reported temporary directories. Both
`-o app` and `-oapp` work, as do `-I dir` and `-Idir`. Use `-j N` (or
`-jN`, `--jobs N`) to compile up to `N` translation units in parallel.
Run `./qcc -h` for a short summary, `./qcc --help` for all options, or
`./qcc` with no arguments for the short help dialog.

### GCC-compatible options

QCC uses its own frontend and QBE for ordinary C99 builds. Use `-std=c99`
or `-x c` to request C99 or force C input, and `-x none` to resume extension
detection. The native driver supports these controls:

| Options | Behavior |
| --- | --- |
| `-###`, `-v` | Print a quoted plan without building, or trace commands during a build |
| `-time`, `-pass-exit-codes` | Report elapsed subprocess times or return the highest failed phase status |
| `-Wa,...`, `-Xassembler ARG` | Pass arguments through cc to the assembler |
| `-DNAME[=VALUE]`, `-UNAME` | Define or undefine preprocessor macros before input is processed |
| `-include FILE`, `-imacros FILE` | Force-include a file, or process only its macro definitions |
| `-isystem DIR`, `-iquote DIR`, `-idirafter DIR`, `-nostdinc` | Customize header search order or disable standard include directories |
| `-l LIB`, `-L DIR` | Link a library or add a library search directory in input order |
| `-static`, `-rdynamic`, `-nostdlib`, `-nostartfiles`, `-nodefaultlibs` | Pass common linker controls through to cc |
| `-Wl,...`, `-Xlinker ARG` | Pass arguments to the linker in input order |
| `-pie`, `-shared` | Select the executable or shared library link mode |
| `-B DIR`, `-no-canonical-prefixes` | Search DIR for QBE and pass toolchain prefix controls to cc |
| `-j N`, `--jobs N` | Compile up to N translation units in parallel worker processes |
| `-fstack-protector`, `-fstack-protector-strong`, `-fstack-protector-all`, `-fno-stack-protector` | Control Linux `%fs:0x28` stack-canary checks (default strong) |
| `-dumpversion`, `--version` | Report the QCC version |
| `-P`, `-w` | Suppress `-E` line markers / suppress warnings |
| `-fdiagnostics-show-caret`, `-fno-diagnostics-show-caret` | Enable or disable source-line and caret context after each diagnostic |
| `-fdiagnostics-color[=auto\|always\|never]`, `-fno-diagnostics-color` | Select diagnostic color mode |

**GCC compatibility mode** runs the entire command with the installed
`gcc` when it requires GCC-specific frontend or pipeline behavior. This
applies to C++ and assembly inputs, other language standards, `-Wp,...`,
`-Xpreprocessor`, `-pipe`, `-save-temps=cwd`, `-save-temps=obj`, `-specs=`,
`--sysroot=`, `-foffload=`, `--param`, and otherwise unhandled `-g`, `-f`,
`-m`, `-O` and `-W` families. Use `-v` to see the selected compiler.
These invocations require GCC and the relevant language or target components.
QCC AST and IR dumps are available only in native mode.

`-dumpmachine`, `-dumpspecs`, `-print-*`, `--target-help` and filtered
`--help=` queries report the installed GCC toolchain's configuration.
`-print-prog-name=qbe` uses QCC's own program search. Use `-v --help`
for subprocess help. Available sysroot suffixes and offload targets depend
on the host GCC build.

## Loop optimizations

The default native pipeline runs `loop-vectorize` and `loop-unroll` after
SSA promotion and scalar cleanup. Both recognize straight-line, unit-step
`for` loops with a constant nonnegative start, a signed `<` bound and a
positive even trip count. Inspect the result with `./qcc --dump-ir file.c`.

* `loop-vectorize` packs two adjacent 32-bit words into one 64-bit QBE
  operation for constant fills and in-place AND, OR and XOR with a constant.
  It skips units containing volatile or atomic qualifiers because the IR
  does not retain those qualifiers on individual accesses.
* `loop-unroll` duplicates eligible scalar bodies of up to 12 instructions,
  preserving memory order and carrying reduction values into the second
  iteration. Calls and loops with additional branches are excluded.

## Build

### Autotools

The checkout includes an executable `configure` script. With GNU Make, a
C99 compiler and the usual archive tools installed, run `./configure`
and `make` in the repository root, or use a separate build directory:

```sh
mkdir -p build/autotools
cd build/autotools
../../configure --prefix="$HOME/.local"
make -j4
make check
make install
```

The default `--with-qbe=auto` uses `qbe` from PATH when it is QBE 1.3 or
newer (detected via the `amd64_win` target in `qbe -h`, since QBE prints
no version number). If PATH has no QBE or an outdated one, the first
build downloads QBE 1.3 from c9x.me over HTTPS, verifies its pinned
SHA-256 and builds `qcc-qbe` alongside `qcc`. This
requires curl or wget, sha256sum or shasum, tar and xz. The verified
archive is cached in the build directory until `make clean`.
Use `--with-qbe=system` to forbid downloads or `--with-qbe=bundled` to
force the private backend. The private backend uses Linux
`/proc/self/exe` to locate its sibling executable. Keep both files together.

`make check` needs Python 3, GCC with C++ support and binutils.
Use `make install DESTDIR=/path/to/stage` for packaging and
`make uninstall` to remove installed files. Configure in a separate
directory to keep the generated GNUmakefile separate from the plain build.

After editing `configure.ac` or `GNUmakefile.am`, run `autoreconf -fi` with
Autoconf and Automake installed. Include the regenerated files with your
changes. Use `--enable-maintainer-mode` for automatic regeneration during
development.

### Cleaning

`make clean` removes compiler and test binaries, object files, dependency
metadata, Autotools caches and backups, and the private QBE build and
download. The next bundled build needs network access. The active
`GNUmakefile` and `config.status` remain available for rebuilding.
Use `make distclean` to remove the configuration too. Run cleanup in each
separate build directory. Both targets keep the shipped `configure` script
and its support files.

### Plain Makefile

Without a configured GNUmakefile, GNU Make uses the standalone Makefile.
It shares the verified QBE download script with Autotools. The default
`QBE=auto` uses the system backend when PATH has QBE 1.3 or newer and
otherwise bundles QBE 1.3. Use `make QBE=system`
to require it or `make QBE=bundled` to build a private copy. Pass the same
selection to `make install` if overriding the default. Development and
release builds share the backend cache in `build/plain/.qbe-build`.

On Windows, the Makefile includes `Makefile.windows` and builds a native
`qcc.exe` plus a native `qcc-qbe.exe` with `clang-cl` (or another
MSVC-compatible compiler selected with `WIN_CC`). The pinned QBE 1.3 source is
verified, compiled with the same compiler, and bundled beside the driver. For
the default Linux target, `qcc.exe`
discovers a Linux sysroot from WSL (`wsl.exe -e wslpath -w /`), or from
`QCC_SYSROOT` when set, so system headers such as `<stdio.h>` resolve without
extra flags. Pass `-isystem` / `-I` to use another header tree.
`make install` builds the release `qcc.exe` and `qcc-qbe.exe` and installs both
under `$(PREFIX)\bin`, defaulting to `%USERPROFILE%\.local\bin`. `DESTDIR` is
supported for staged packaging, and `make uninstall` removes the installed
binaries.

The `scripts/install.ps1` PowerShell wrapper runs the same targets and accepts
`--prefix DIR`, `--destdir DIR` and `--uninstall`. `scripts\install.bat` is a
cmd.exe launcher for the same script.

```powershell
.\scripts\install.ps1
.\scripts\install.ps1 --prefix C:\Tools\qcc
.\scripts\install.ps1 --uninstall
```

To build a development binary with debug information, run:

```sh
make
```

To build an optimized release binary in `build/release/qcc` (`-O2 -DNDEBUG`),
run:

```sh
make release
```

`make install` builds and installs the release binary by default. It installs
the binary under `$(PREFIX)/bin`. When run as root the default prefix is
`/usr/local` (`/usr/local/bin`); when run as an ordinary user it defaults to
`$HOME/.local` (`$HOME/.local/bin`), so no `sudo` or `PREFIX` is needed.
`DESTDIR` is supported for staged packaging.

```sh
make install
```

Use `PREFIX` to choose another location, and `make uninstall` to remove it.

```sh
make install PREFIX="$HOME/.local"
make uninstall PREFIX="$HOME/.local"
```

The `scripts/install.sh` wrapper runs the same targets and also accepts
`--prefix DIR` and `--uninstall`.

```sh
./scripts/install.sh
./scripts/install.sh --uninstall
```

The wrapper runs the same targets, so its default prefix also depends on
whether it is invoked as root or as an ordinary user.

Use `make check` to run the unit probes, frontend and negative diagnostic
suites, and the end-to-end compile-and-run suite. `make selfhost` performs a
two-stage self-hosting build, and `make sanitize-check` reruns the unit,
frontend, negative and end-to-end suites under AddressSanitizer and
UndefinedBehaviorSanitizer. `make check-all` combines all three, and
`make fuzz` runs the bounded Csmith-backed compiler fuzzer. See
[`docs/testing.md`](docs/testing.md) for the test layout and instructions on
adding cases.

```sh
make check
make selfhost
make sanitize-check
make fuzz
```

## License

This project is licensed under the [MIT](/LICENSE) license.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
