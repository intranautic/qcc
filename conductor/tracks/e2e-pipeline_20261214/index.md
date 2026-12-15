# Track: End-to-End Compile Pipeline

**ID:** e2e-pipeline_20261214
**Status:** Pending

Connects the frontend, the IR lowering and SSA work, the QBE IL emitter and the
driver so that `qcc` compiles a C program end to end: frontend → checked AST →
IR in SSA form → QBE IL → `qbe` → `cc`.

## Documents

- [Specification](./spec.md)
- [Implementation Plan](./plan.md)

## Progress

- Phases: 0/5 complete
- Tasks: 0/13 complete

## Blocked On

- `driver-options_20261214` — `Config`, `config_parse` and `src/main.c`
  argument handling; this track extends them.
- `ir-ssa_20261214` — lowering, CFG, SSA and the `--dump-ir` dump; currently
  held at its own Phase 0 gate.
- `qbe-emit_20261214` — the QBE IL builder and textual emitter.
- Transitively `declarator-raise_20261214` (the gate `ir-ssa_20261214` waits
  for) and `pp-gaps_20261214` for `-I` search-path behavior.

## Quick Links

- [Back to Tracks](../../tracks.md)
- [Product Context](../../product.md)
- [Tech Stack](../../tech-stack.md)
