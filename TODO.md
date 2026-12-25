# IR Pass / Analysis API Refactor — TODO

Status: design (expanded 2026-12-24). Implementation in progress.
Base: qcc C compiler, IR in `include/qcc/llir.h` + `cfg.h` + `ssa.h`, passes in `src/optimize.c` + `include/qcc/optimize.h`.

## Goals

- Quick development of new IR transformations and analyses (a new pass should be ~10-20 lines).
- Consistent mutation semantics: invariants hold or the mutation fails atomically.
- Clear granularity: module / function / block / instruction, with analyses at each level.
- Explicit mutability: mutable working IR, read-only analyses, versioned invalidation.
- Control-flow flattening and other whole-CFG rewrites must be expressible through the IR mutation API (inspired by Binary Ninja / LLVM).
- `make check` stays green after every phase.

## Expanded scope (new)

### A. Handles + locality (inspiration: LLVM Value*/BasicBlock*, Binary Ninja IL)

Replace raw pointers (`IrTemp*`, `IrBlock*`, `IrInst*`, `IrFunction*`) with typed handles (uint32 indices) into dense, contiguous arrays. Handles are stable across reallocation (index into a slab/vector), optimize cache locality, and make mutation (insert/delete/reorder) O(1) amortized via free-lists rather than O(n) linked-list splicing.

- `IrTempH`, `IrBlockH`, `IrInstH`, `IrFuncH`, `IrDataH` — opaque uint32 handles. 0 = invalid (null).
- Dense arrays: `IrModule` owns `IrFunc[]` + `IrData[]`; `IrFunction` owns `IrBlock[]` + `IrTemp[]`; `IrBlock` owns `IrInst[]`.
- Free lists for reuse; periodic compaction to reclaim holes.
- All handle operations wrapped in a public API: `api.c` / `api.h`. No pass code touches arrays directly.

### B. Mutable IR vs. immutable SSA (inspiration: LLVM's split between mutable IR and SSA analyses, Binary Ninja's IL model)

- The mutable IR is the working set. It is NOT required to be in SSA form.
- SSA is an optional, immutable analysis view produced on demand: `ssa_analyze(function)` returns a read-only `SsaView` with def-use chains, dominance, and phi placement. It is cached by (function, version) and invalidated on mutation.
- Passes that want SSA call `ctx_ssa(ctx)` and get the immutable view; they never mutate it. If a pass needs to change the IR, it mutates the base IR and the SSA view is recomputed lazily.
- This mirrors LLVM's "IR is mutable, SSA verification is separate" and Binary Ninja's "analysis results are derived, never the source of truth."
- **Binary Ninja insight — IL instruction list is the source of truth.** CFG and SSA forms are derived, immutable artifacts computed from the IL. You never mutate SSA directly; you mutate the non-SSA IL instructions, then rebuild CFG (via `finalize()`) and SSA (via `generate_ssa_form()`). Our version-bump + lazy analysis recomputation mirrors this exactly: every structural mutation bumps the function version, and stale analyses (CFG, dominators, SSA view) are freed and recomputed on next access. Do NOT try to incrementally patch CFG/SSA — rebuild from scratch after mutations, as Binary Ninja does.
- **Binary Ninja insight — AnalysisContext holds live IL.** Always read/modify IL through the pass context (`PassContext`), never through stale function pointers. The `PassContext` holds the live, in-progress function; the `IrFunction` object may hold stale data from a previous analysis pass. Our `ctx->function` is the live reference.
- **Binary Ninja insight — finalize() rebuilds CFG via BFS from entry.** After rewiring terminators or inserting blocks, the CFG is reconstructed by traversing from the entry block. Our `cfg_refresh` must handle this (already designed to recompute nodes/edges/reachability/RPO in place). Ensure it works for flattened CFGs (single entry, all blocks reachable via dispatcher).

### C. Control-flow flattening support

The IR mutation API must support arbitrary CFG rewrites:
- Add/remove/reorder basic blocks within a function.
- Rewire terminators (jmp/jnz) to any block in the same function.
- Split/merge blocks and edges (already exist; keep).
- Insert dispatcher blocks, state variables, switch-on-state patterns (flattening).
- The handle-based arrays make block reordering O(1) (swap + fixup terminators) instead of O(n) linked-list surgery.
- `ir_verify_function` must handle flattened CFGs (single entry, all blocks reachable via the dispatcher).
- **Binary Ninja insight — replace_expr is 1-to-1, multi-instruction transforms need insert+delete.** Binary Ninja's `replace_expr` swaps one expression for another (1-to-1). For transforms that insert or delete multiple instructions (e.g., flattening a block into a dispatcher), you need insert + delete primitives, not just replace. Our transaction wrapper (`IrTxn`) must support multi-instruction insertion/deletion within a single atomic commit, with rollback on failure. The `ir_rewrite_insts` helper handles 1-to-1 rewrites; multi-instruction transforms use explicit `ir_append`/`ir_erase_inst` inside a transaction.
- **Binary Ninja insight — finalize() derives CFG from IL, never wire edges manually.** Normal IL transformations never manually set CFG edges. They change branch instructions (`jmp`/`jnz` targets) and call `finalize()` to derive the CFG. Our `cfg_refresh` serves this role. Passes should mutate terminators and let `cfg_refresh` rebuild — never directly manipulate `CfgNode.succs`/`preds`.

### D. Transaction scope (open question)

Two options under consideration:

- **Option 1: Per-function transactions** (current design). Each `IrTxn` scopes to one function. Interprocedural passes manage multiple transactions.
- **Option 2: Global module transaction.** A single `IrTxn` covers the whole module; all mutations (intra- and inter-procedural) are tracked in one redo-log. Simpler for global passes (global DCE, inlining, flattening across functions), but coarser rollback granularity.

Decision deferred. For now, implement per-function transactions (Option 1) but structure the redo-log so it can be lifted to module scope later without API changes. The redo-log records (function, operation, inverse) triples, so a module-level transaction is just "begin on all functions."

## Current pain points

1. Pass signature too coarse: `optpass_t = int (*)(IrModule*)`. Every pass re-walks `module->first`; no per-block/per-inst callback.
2. Analyses recomputed from scratch in every pass (CFG, dominators, SSA). No cache.
3. No invalidation tracking: `cfg_refresh` exists but nothing records staleness.
4. Mutations untransactional: a pass that fails mid-way leaves half-mutated IR.
5. No change-tracking/fixpoint: `opt_run_default` hardcodes an 18-element pipeline; passes return 0/-1, so the runner can't distinguish "no change" from "changed".
6. SSA is all-or-nothing: `ssa_construct_function` promotes a whole slot list; no scoped repair.
7. Temp ownership implicit: `IrValue.temp` is a raw pointer; nothing tracks use-def.
8. No mutation-safe iterators; passes hand-roll `next` pointer juggling.
9. Linked-list IR has poor cache locality and O(n) mutation cost.

## Design

### 1. Layered granularity

- Module passes: whole-module (global DCE, data layout) — rare.
- Function passes: the 90% case. Framework iterates `module->first..last`, calls pass per function, collects a "changed" bit.
- Block/instruction transforms: exposed as matchers, not passes. `ir_rewrite_insts(block, match, apply, data)` walks insts and applies rewrites; instcombine becomes a table of (pattern, replacement) rules.

Pass signature becomes function-level with a context:

```c
typedef enum { PASS_MODULE, PASS_FUNCTION, PASS_BLOCK } PassLevel;
typedef int (*pass_fn)(PassContext *ctx, void *target);
```

### 2. Pass context + analysis cache

```c
typedef struct PassContext {
    IrModule    *module;
    IrFunction  *function;     /* set for function-level passes */
    AnalysisCache *analyses;   /* lazy, version-keyed */
    PassStats   *stats;
    int          changed;      /* set by helpers; pipeline uses for fixpoint */
} PassContext;
```

Analyses are first-class, versioned objects. Lazy getters compute on first call and cache by `(function, version)`:

```c
Cfg     *ctx_cfg(PassContext *ctx);
size_t  *ctx_idom(PassContext *ctx);
SsaView *ctx_ssa(PassContext *ctx);   /* immutable SSA analysis view */
Liveness* ctx_liveness(PassContext *ctx);
```

Each `IrFunction` gets a `uint64_t version` bumped by every mutation helper. Stale analyses are freed and recomputed.

### 3. Mutability model: mutable IR, guarded mutations

- Field mutation (op, dest, a, b, mem_width, ...) is direct and cheap; pass sets `ctx->changed = 1`. Does not invalidate CFG (only dataflow).
- Structural mutation goes through `ir_*` helpers, plus a version bump and analysis invalidation.
- Transaction wrapper for multi-step rewrites (per-function now, liftable to module later):

```c
IrTxn txn;
ir_txn_begin(&txn, ctx->function);
  ir_erase_inst(b, i);
  ir_append(b, IR_COPY, d, a, ir_none());
  ...
if (ir_txn_commit(&txn) != 0) { /* rollback already done */ }
```

- SSA repair as a scoped operation. `ctx_ssa(ctx)` returns the immutable view; passes never mutate it. If a pass mutates the base IR, the SSA view is recomputed lazily on next access.

### 4. Consistency rules (enforced, not hoped for)

Codify invariants checked on `ir_txn_commit` and in `ssa_verify`:

1. Every block's last inst is a terminator (IR_RET/IR_JMP/IR_JNZ) or the block is open with no insts.
2. Every IR_JNZ/IR_JMP target is a block in the same function; no dangling block pointers.
3. Phi arg count == predecessor count; each phi's pred block is actually a predecessor.
4. Every IrTemp referenced by an inst belongs to the same function.
5. (SSA mode) each temp has exactly one definition; every use is dominated by its def.

`ir_verify_function(f)` (cheap, O(n)) checks 1-4, callable in debug builds after every pass.

### 5. Quick-dev ergonomics

- Mutation-safe iterators: `IR_FOREACH_INST(b, i)`, `IR_FOREACH_INST_SAFE(b, i, next)`, `IR_FOREACH_BLOCK(f, b)`, `IR_FOREACH_FUNCTION(m, f)`.
- Rewrite helper for instcombine: `ir_rewrite_insts(block, match, apply, data)`.
- Pass return convention: 0 = no change, 1 = changed, -1 = error. Pipeline runner loops function passes to a fixpoint (bounded) when `PASS_FIXPOINT` is set.
- Tracing: `IR_TRACE(ctx, "folded %zu insts in %s", n, f->name)` gated by `--trace-passes`.
- Scratch temps: `ir_temp_scratch(f)` auto-removed if unused at function end.

### 6. Pipeline / ordering

Replace the hardcoded array in `opt_run_default` with a declarative pipeline with flags `PASS_REQUIRES_CFG`, `PASS_REQUIRES_SSA`, `PASS_INVALIDATES_CFG`, `PASS_FIXPOINT`.

### 7. Handles + locality (NEW)

- `IrTempH`, `IrBlockH`, `IrInstH`, `IrFuncH`, `IrDataH` — opaque uint32 handles. 0 = invalid.
- Dense arrays: `IrModule` owns `IrFunc[]` + `IrData[]`; `IrFunction` owns `IrBlock[]` + `IrTemp[]`; `IrBlock` owns `IrInst[]`.
- Free lists for reuse; periodic compaction.
- All handle operations in `api.c` / `api.h`. No pass code touches arrays directly.
- Handles make mutation O(1) amortized and improve cache locality for traversal.

### 8. SSA as immutable analysis (NEW)

- Mutable IR is the working set; not required to be in SSA.
- `ssa_analyze(function)` returns a read-only `SsaView` with def-use chains, dominance, phi placement. Cached by (function, version).
- Passes that want SSA call `ctx_ssa(ctx)`. They never mutate it. Base IR mutation invalidates the view lazily.
- Mirrors LLVM's "IR is mutable, SSA verification is separate" and Binary Ninja's "analysis results are derived."

### 9. Control-flow flattening (NEW)

- IR mutation API supports arbitrary CFG rewrites: add/remove/reorder blocks, rewire terminators, split/merge blocks and edges, insert dispatcher blocks and state variables.
- Handle-based arrays make block reordering O(1) (swap + fixup) instead of O(n) linked-list surgery.
- `ir_verify_function` handles flattened CFGs (single entry, all blocks reachable via dispatcher).

### 11. Opaque pointers / PIMPL idiom (NEW)

All classes in the transformation pass API must use the opaque pointer (PIMPL) idiom. No struct fields may be accessed directly by pass code or external callers.

- `PassContext`, `AnalysisCache`, `Analysis`, `OptPass`, `Optreg`, `IrTxn`, and any future API class: declared as `typedef struct Foo Foo;` in the public header (incomplete type). Full definition lives only in the corresponding `.c` file.
- All construction, field reads, and field writes go through accessor functions: `foo_new()`, `foo_free()`, `foo_get_bar()`, `foo_set_bar()`. No direct `ctx->field` or `ctx.field` access anywhere in pass code, tests, or external callers.
- This enforces encapsulation, allows ABI-stable evolution (add/remove/rename fields without recompiling callers), and prevents accidental invariant violations (e.g., bumping version without invalidating analyses).
- Mutation helpers that bump versions, invalidate caches, or update state must be internal to the implementation file, not exposed as field writes.
- The `IR_FOREACH_*` macros are the one exception: they operate on the IR's own (now-opaque-via-API) node pointers, but traversal state is managed internally.

### 12. Transaction scope (open question)

- Option 1: Per-function transactions (current). Interprocedural passes manage multiple.
- Option 2: Global module transaction. Single redo-log for all mutations. Simpler for global passes.
- Decision deferred. Implement per-function now but structure redo-log so it can be lifted to module scope later (redo-log records (function, operation, inverse) triples; module transaction = begin on all functions).

## Migration path (incremental, no big bang)

- Phase 0 (NEW, foundation): Create `api.h`/`api.c` with handle types and handle-based accessors. Add alongside existing pointer API (additive, non-breaking). No existing code changes. All new types use opaque pointer / PIMPL idiom.
- Phase 1 (additive): Add version counters, AnalysisCache, PassContext, ir_verify_function. Keep optpass_t working. PassContext and AnalysisCache must be opaque (PIMPL) — define struct in .c, expose only typedef + accessors in header. No direct field access.
- Phase 2 (convert passes): Convert 9 passes to function-level with context, one at a time. make check after each. Passes must use accessor functions only (no ctx->field).
- Phase 3 (transactions + fixpoint): Add IrTxn, change pass return to 0/1/-1, fixpoint loop. Collapse 18-step pipeline to ~6 passes iterated. IrTxn is opaque (PIMPL).
- Phase 4 (matchers): Rewrite instcombine/constfold as rule tables.
- Phase 5 (handles migration): Convert linked lists to dense arrays. Start with temps, then blocks, then insts, then functions/data. make check after each sub-step.
- Phase 6 (SSA as analysis): Refactor ssa_construct_function into ssa_analyze returning immutable SsaView. make check.
- Phase 7 (global transaction, if decided): Lift redo-log to module scope.

## Open questions

- Handles vs. pointers: resolved — handles (uint32 indices). Pointers become handles internally; public API uses handles.
- SSA repair scope: forbid SSA-breaking passes by default (declare PASS_PRESERVES_SSA), allow opt-in with explicit repair.
- Analysis invalidation granularity: version-per-function + module-level version.
- Transaction scope: per-function now, liftable to module later (open question, not decided).
- Parallelism: function passes are embarrassingly parallel; context design doesn't block it later.

## Tasks

### Phase 0 — Handle foundation (api.c / api.h)
- [x] Define handle types in `api.h`: `IrTempH`, `IrBlockH`, `IrInstH`, `IrFuncH`, `IrDataH` (uint32, 0 = invalid).
- [x] Create `api.c` with handle-based accessors: `ir_func_get`, `ir_block_get`, `ir_inst_get`, `ir_temp_get`, and their `_count` / `_first` / `_next` iteration helpers.
- [x] Add dense-array storage to `IrModule`/`IrFunction`/`IrBlock` behind `#ifdef QCC_USE_HANDLES` (disabled by default; additive, non-breaking).
- [x] Build + make check green. Commit.

### Phase 1 — Foundation (additive, non-breaking)
- [x] Add `uint64_t version` to IrFunction (llir.h). Bump in every ir_* mutation helper.
- [x] Add module-level `uint64_t version` to IrModule; bump on any function mutation.
- [x] Add AnalysisCache + Analysis struct + ctx_cfg/ctx_idom/ctx_ssa/ctx_liveness lazy getters (extend optimize.h or new `qcc/analysis.h`).
- [x] Add `ir_verify_function(f)` (checks terminators, targets, phi-arg counts, temp ownership). Debug-build callable.
- [x] Add PassContext struct. Keep optpass_t working (context optional).
- [x] Add IR_FOREACH_* macros and ir_rewrite_insts helper skeleton.
- [x] Build + make check green. Commit.

### Phase 2 — Convert passes
- [x] Convert `opt_pass_constfold` to function-level with context (simplest). make check.
- [x] Convert `opt_pass_dce`. make check.
- [x] Convert remaining 7 passes one at a time. make check after each.
- [x] Update opt_register_defaults / opt_run_default to use new pass entries. make check.

### Phase 3 — Transactions + fixpoint
- [x] Add IrTxn begin/commit/rollback with snapshot or redo-log (per-function, liftable to module).
- [x] Change pass return to 0 (no change) / 1 (changed) / -1 (error).
- [x] Convert pipeline to fixpoint loop (bounded iterations).
- [x] Collapse opt_run_default 18-step list to ~6 passes iterated. make check.

### Phase 4 — Matchers (ergonomics)
- [x] Rewrite instcombine as a rule table over `ir_rewrite_insts`.
- [x] Dispatch unary and binary constfold rules through the same rewrite traversal.
- [x] Gate `IR_TRACE` with `--trace-passes`; send pass names and rewrite counts to stderr.
- [x] Clean up unreferenced `ir_temp_scratch` values after registered passes and on transaction commit. Use `ir_temp_id_limit` for ID-indexed storage because surviving handles can have gaps.

### Phase 5 — Stable slab implementation plan

**Goal:** Make handle lookup constant time and store related objects together without invalidating live pointers when storage grows.

**Architecture:** Use fixed-size contiguous pages behind an opaque `IrPool` (`src/ir_pool.h`, `src/ir_pool.c`). A growable index maps owner-local handles to slots. Keep a packed array of live slots for storage iteration, separate from logical IR order. Recycle vacant slots without reissuing deleted handles. Compact the index of live slots only; moving live objects would invalidate `IrValue` and other borrowed pointers.

**Tech stack and spec:** C99, `include/qcc/api.h` and `src/api.c`, section 7 above. Stable slabs supersede the single reallocating array proposal. Keep zero invalid, hide storage from passes, and preserve iteration order. Raw pointers expire on deletion or transaction rollback.

**Review focus:** Growth with retained pointers, holes and reuse, rollback after deletion, instruction moves between blocks, and module pruning with live siblings.

For each step, add the named regression in `tests/test_llir.c` first, reproduce the failure with `make build/test_llir && ./build/test_llir`, then implement and require `make check` to exit 0 before committing by path on `main`.

- [x] **Temps:** `test_temp_pool_growth` covers page growth, scratch slot reuse and discarded transaction handles. `ir_temp` preserves `id + 1`; rollback retains the highest issued ID. Snapshot value remapping uses direct handle lookup.
- [x] **Blocks:** `test_block_pool_order` verifies stable handles across insertion, removal and rollback. Construction, removal, lookup and snapshots use the block pool.
- [x] **Instructions:** `test_inst_pool_moves` verifies stable pointers and handles across block split/merge, block-validated lookup, stale handles after erase, and rollback. Builders, PHI insertion, destruction and snapshots use the function-owned instruction pool.
- [x] **Functions and data:** `test_module_pool_prune` grows both pools, prunes a function and checks surviving handles, data order and counts. Module builders, pruning and teardown use the function/data pools; transaction snapshots remain independent of module ownership.
- [x] **Traversal:** `test_pool_erase_iteration` erases the first, consecutive middle and final instructions during traversal and verifies every original node is visited once with stable survivor order. Builders, passes, analyses, emitters and tests use `ir_*_successor` accessors and `ir_reorder_blocks`; migrated node links in `include/qcc/llir.h` are now owner-local order handles.

### Phase 6 — SSA as immutable analysis
- [x] Refactor ssa_construct_function into ssa_analyze returning immutable SsaView. `ssa_analyze` derives defs (with def counts), uses, CFG/dominators, dominance frontier and phi placement without mutating the IR; the mutating promotion engine remains as `ssa_promote`, driven by a precomputed view.
- [x] Add ctx_ssa(ctx) lazy getter with version-based caching, mirroring ctx_cfg: cached by (function, version), freed and recomputed lazily after base-IR mutation.
- [x] Update passes to use ctx_ssa instead of direct SSA mutation: mem2reg obtains the view via ctx_ssa and promotes through ssa_promote over the borrowed view; ssa_construct_function is removed. Module wrappers no longer pre-free the analysis cache that pass_context_free owns.
- [x] make check. `test_ssa_view_analysis` covers view immutability, def/use/phi/dominance queries, multiply-defined temps, and ctx_ssa caching/invalidation on mutation.

### Phase 7 — Global transaction (decided: both scopes)
- [x] Lift the transaction to module scope: `IrModuleTxn` records function and data ordering by handle and snapshots function contents lazily, so untouched functions cost nothing. Rollback restores snapshotted function contents, drops definitions created inside the transaction and rebuilds the recorded ordering; commit keeps every change.
- [x] Add ir_txn_begin_module / ir_txn_commit_module / ir_txn_rollback_module / ir_txn_free_module, plus ir_txn_module, ir_txn_module_changed, ir_txn_module_set_changed and ir_txn_module_function (lazy per-function snapshot). `tests/test_llir.c` covers rollback (contents, ordering, created definitions), commit and partial rollback.
- [ ] Update global passes (global DCE, inlining) to use module transactions. Deferred: `ir_module_prune` frees definitions and their handles are never reissued, so a prune cannot be undone and wrapping global DCE in a transaction would advertise an atomicity it cannot deliver. Module transactions are the substrate for the next genuinely multi-function pass (inlining), which can snapshot every function it edits.
- [x] make check.


### Phase 8 — Port optimization passes to new API (analyses vs transforms)
- [x] Separate analyses from optimization passes: create AnalysisRegistry distinct from Optreg. Analyses are read-only, cached, invalidated by version bump. Optimization passes are transformative, return 0/1/-1. (Phase 8.1, commit dcf588f)
- [x] Port all existing TRANSFORMATIVE passes to the new function-level API: constfold, instcombine, copyprop, dce, cfg-simplify, mem2reg, loop-vectorize, loop-unroll. (global-dce stays module-level as it prunes module data.)
- [x] Make Optreg invoke function-level passes directly (framework iterates functions, manages PassContext, tracks changed). Remove module-level wrappers or make them thin shims.
- [x] Analyses (CFG, dominators, SSA verification, liveness) registered separately and cached via AnalysisCache, invalidated on mutation.
- [x] make check.

## Recommendation

Start with Phase 0 + Phase 1 (handle foundation + context/analysis cache) to validate the ergonomics and locality gains without breaking existing code. Phase 0 is purely additive (new files, new types behind a flag). Phase 5 (handles migration) is the riskiest and should be its own brainstorm once Phase 0-2 land. Phase 6 (SSA as analysis) depends on Phase 1's version tracking.

Implement incrementally: one phase per commit, `make check` green after each.
