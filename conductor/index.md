# Conductor - qcc

Navigation hub for project context.

## Quick Links

- [Product Definition](./product.md)
- [Product Guidelines](./product-guidelines.md)
- [Tech Stack](./tech-stack.md)
- [Workflow](./workflow.md)
- [Tracks](./tracks.md)

## Active Tracks

- [declarator-raise_20261214 — Declarator and Type-Model Raise](./tracks/declarator-raise_20261214/index.md) — complete; gate closed on orchestrator verification after three oracle reviews; unblocks expr-completeness_20261214 and ir-ssa_20261214
- [ir-ssa_20261214 — IR Lowering and SSA Construction](./tracks/ir-ssa_20261214/index.md) — in progress, stopped at the Phase 0 gate: the declarator raise is incomplete (Task 2.2 in flight, Task 3.1 not run)
- [arrays-typedef_20261214 — Arrays and Typedef](./tracks/arrays-typedef_20261214/index.md) — pending, starts after declarator-raise_20261214 lands
- [aggregates-enums_20261214 — Aggregates and Enums](./tracks/aggregates-enums_20261214/index.md) — pending, starts after declarator-raise_20261214 and arrays-typedef_20261214 land
- [pp-gaps_20261214 — Preprocessor Gaps](./tracks/pp-gaps_20261214/index.md) — in progress; angled includes now also search the default system directories after `-I` (preprocessor only — the checker still rejects most libc constructs)
- [qbe-emit_20261214 — QBE IL Emitter](./tracks/qbe-emit_20261214/index.md) — complete; builder, printer and qbe round-trip tests green
- [driver-options_20261214 — Compiler Driver and Option Handling](./tracks/driver-options_20261214/index.md) — in progress, independent; owns src/main.c, src/config.c, include/qcc/config.h
- [diagnostics_20261214 — Improved Diagnostics Rendering](./tracks/diagnostics_20261214/index.md) — complete; opt-in caret rendering, default output unchanged
- [e2e-pipeline_20261214 — End-to-End Compile Pipeline](./tracks/e2e-pipeline_20261214/index.md) — pending, blocked on ir-ssa_20261214 (driver-options and qbe-emit complete)

- [expr-completeness_20261214 — Expression Completeness for Lowering](./tracks/expr-completeness_20261214/index.md) — in progress; Phase 0 gate closed on the completed declarator raise, Phase 1 (unary `&`/`*` and casts) next; required before ir-ssa lowering

## Getting Started

Run `/conductor:new-track` to create your first feature track.
