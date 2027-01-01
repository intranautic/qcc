# Documentation

The compiler is a pipeline of small components that share a translation unit,
a target profile and a typed low-level IR. Each component has its own page:

## Overview

* [Architecture](architecture.md) — end-to-end pipeline, ownership, component
  contracts and the current structure.
* [Driver](driver.md) — command-line modes, include search, toolchain
  contract and the supported end-to-end C subset.
* [Target profile](target.md) — the x86-64 Linux LP64 type table used by the
  frontend and lowering.
* [Symbols and AST](symbol.md) — declaration/binding representation and
  semantics annotations.
* [Diagnostics](diagnostics.md) — located error helpers, source/caret
  rendering, color modes and driver options.
* [Testing](testing.md) — unit probes, frontend/diagnostic suites, end-to-end,
  self-hosting, sanitizers and the Csmith-backed fuzz suite.
* [Todo](todo.md) - open compiler-wide work.
* [Roadmap](roadmap.md) - ordered milestones from the native x86-64 backend to a
  complete toolchain, including ABI, linker, runtime, conformance, and self-host
  gates.

## Components in compile order

1. [Lexical analysis](lexer.md) — preprocessing token scan, token
   classification, include splicing and phase-7 literal conversion.
2. [Preprocessor](preprocessor.md) — directives, includes, macro expansion,
   conditional evaluation and `#if` expressions.
3. [Local literals and constant evaluation](literal.md) — the shared
   `literal.c` module for character/string decoding, integer/float spellings,
   literal validation and typed scalar constant folding.
4. [Syntax parsing](parser.md) — recursive-descent parser, AST construction
   and parser-time constant evaluation.
5. [Semantics and type checking](semantics.md) — bindings, target-based type
   checking, conversion annotations, initializers, atomic builtins and the
   post-check validator.
6. [AST lowering and the low-level IR](lowering.md) — translation of the
   checked AST into typed LLIR, data initializers, atomics, variadics and TLS.
7. [CFG, SSA construction and verification](ssa.md) — control-flow graphs,
   dominators, dominance-frontier phi placement, renaming and SSA invariants.
8. [Machine-independent optimization](optimization.md) — pass registry,
   default pipeline, scalar/CFG passes, mem2reg delegation to SSA,
   loop vectorization/unrolling and global DCE.
9. [Virtual-register placement](regalloc.md) — type-class coloring and copy
   coalescing helper (covered by unit tests; the baseline native backend uses
   fixed stack slots).
10. [Native code generation](codegen.md) — x86-64 lowering, ELF64/COFF64
    object writing, runtime helpers and linker driver handoff.

Lexical analysis, preprocessing and classification run together in one pass
over the token stream because directives change lexer state and expansion is
intentional during scanning. Semantics and lowering communicate through
explicit conversion annotations on AST nodes; lowering never re-derives C
conversion rules. SSA construction is shared by mem2reg and the verifier is
run before and after optimization.
