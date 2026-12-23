# Code generation and QBE emission

Final code generation has two layers:

1. `ir_emit.c` translates the validated/optimized LLIR module into a QBE IL
   module using the finalized register placement.
2. `codegen.c` / `codegen.h` is a builder and printer for QBE IL text. The
   driver writes that text to `<tmp>/<stem>.ssa` and runs
   `qbe -t amd64_sysv`.

## QBE IL builder (`codegen.c`)

The builder owns `QbeModule`, `QbeFunc`, `QbeBlock`, `QbeData`, typed values
and instructions. It provides constructors for:

* functions (exported, variadic, parameters, locals), blocks, labels;
* base types (`W`, `L`, `S`, `D`) and aggregate/data types;
* arithmetic, comparisons, copies, negations, extensions/truncations,
  conversions, loads/stores, allocs, calls (direct/indirect, variadic),
  `vastart`/`vaarg`, phis, jumps, conditional jumps, returns and halt;
* data objects: words, longs, bytes, strings, zero fill, symbolic relocations,
  export and thread-local flags;
* textual printing (`qbe_print`).

A QBE 1.2 workaround is encoded in `qbe_trunc()`: when truncating an
immediate, it emits a normalized 32-bit `w copy` with an explicit `i32`
value; when truncating a temporary, it emits `w and %x, -1` instead of
`w copy %x`. QBE 1.2 otherwise prints a wide constant in `w copy` as a 64-bit
`movl` immediate, which triggers assembler truncation warnings.

## LLIR to QBE translation (`ir_emit.c`)

```c
int ir_emit_qbe(const IrModule *module, const RegAllocPlacement *placement,
                FILE *out);
```

The emitter:

* maps IR types to QBE base types (`IR_W`→`W`, `IR_L`/`IR_PTR`→`L`,
  `IR_S`→`S`, `IR_D`→`D`);
* uses the placement result to name temporaries: colored temps become
  `rwN`/`rlN`/`rsN`/`rdN`; uncolored temps become `tN`. It also suppresses a
  copy instruction when source and destination resolve to the same name.
* emits globals as QBE data with alignment, export/TLS flags, zero-run and
  byte data, and symbol patches; global operands used where QBE requires a
  temporary are copied into auxiliary `gN` temps;
* emits each function with parameters, variadic marker, blocks, all IR
  instructions, phis with incoming block labels, and terminators;
* translates floating comparisons to `feq/fne/flt/fle/fgt/fge` and integer
  comparisons to signed/unsigned QBE comparisons;
* translates calls including variadic direct/indirect calls, `vastart`,
  `vaarg` (and ignores `vaend` as a no-op), TLS global values and
  allocas;
* handles special QBE operand constraints with auxiliary temporaries (for
  example negated immediates or global addresses).

On builder/translation failure it frees the QBE module and returns `-1`; the
driver reports `qcc: error: cannot emit QBE IL` and does not run the backend.

## Backend and assembler

The driver runs `qbe -t amd64_sysv -o <asm> <il>`, then:

* `-S` copies the assembly to the requested output;
* `-c` runs `cc -c <asm> -o <tmp-objs>`;
* linking runs `cc <asm> ...` or compiles each translation unit separately
  and links the objects with forwarded linker arguments.

See [driver.md](driver.md) for the full toolchain contract and temporary-file
handling.
