# Product Definition

## Project

**qcc** — A C compiler written from scratch in C99. The lexer, preprocessor,
parser, semantics and type checking are implemented; IR lowering, SSA
construction and optimization are still stubs, and code generation is
delegated to QBE.

## Problem

Existing compilers are large and hard to modify. qcc gives a small, fully
owned toolchain where IR, optimization and codegen can be changed for
research.

## Target Users

The author and other compiler developers experimenting with IR, SSA and
optimization passes.

## Key Goals

1. Finish the pipeline: IR lowering, SSA construction, optimization passes,
   and QBE code generation.
2. Verify each phase with its own tests.
3. Keep the code small and readable.

## Backend Decision

Code generation targets QBE (see [tech-stack.md](./tech-stack.md)). The empty
`src/x86_backend.c` and `src/x86_regalloc.c` stubs are legacy placeholders,
not a committed goal.
