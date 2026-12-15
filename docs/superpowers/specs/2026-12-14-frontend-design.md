# C99 frontend and the boundary to qcc IR

## Decision and scope

Build the frontend first. It produces a checked, typed translation unit, not
QBE, LLVM, or machine instructions. Later, one lowering pass will translate
that result into qcc's own IR for shared analysis and optimization. Backend
selection must not affect parsing or type checking for a given target.

### Approaches

- Direct AST emission is initially cheap but repeats C lowering per backend.
- A backend builder interface shares traversal but gives qcc no persistent
  representation on which to run and verify whole-function transformations.
- **Selected: typed AST → qcc lowered IR → backend.** Maintaining the IR and
  verifier costs more, but control flow, dataflow and optimization belong to
  qcc and need only be implemented once.

## Frontend contract

- Separate frontend ownership from the `LLIR`, `CFG` and SSA fields and
  includes in `include/qcc/unit.h`. The driver owns the frontend result and
  later IR separately. Neither parser nor semantic analysis imports a backend.
- A translation unit owns its source locations, declarations, types, symbols
  and nodes until destruction, including after scope exit. References between
  nodes and canonical types or symbols are borrowed. Release partial results
  on failure. Report diagnostics with file, line and column; the driver returns
  nonzero on errors and never lowers an invalid unit.
- Tokenize preprocessing tokens before macro expansion; feed the resulting
  C tokens to the parser. Until preprocessing lands, accept directive-free
  fixtures and diagnose unsupported directives rather than ignoring them.
- Replace the single-statement entry in `src/parser.c` with external
  declarations through EOF. Keep scope-sensitive typedef recognition in the
  parser. Share declaration handling between file, parameter and block scopes.
  Track ordinary identifiers, tags, labels and per-aggregate members separately.
- Semantic analysis resolves names, checks declarations and expressions,
  and records types, value categories, implicit conversions, linkage, storage
  duration and initializer meaning. Preserve source spans and distinctions
  such as short-circuit evaluation, volatile access and signed arithmetic.
  Lowering must not redo C name resolution or infer promotions.
- Replace hard-coded type properties in `src/type.c` with a target description
  shared by semantics and lowering. Start with one documented x86-64 Linux
  LP64 profile. Derive layout, alignment, integer ranks and ranges, plain-char
  signedness and floating formats from the profile, not the build host.
  Physical registers and calling convention implementation stay downstream.

## Delivery and evidence

1. Parse complete files with `int` objects, prototypes, function definitions,
   named `int` parameters, `(void)`, local declarations, arithmetic and returns.
   Resolve references and check conflicting declarations and return types for
   this subset. Dump the checked tree for `int f(int x){return x+1;}` followed
   by another definition. Reject undeclared names and trailing garbage.
   Move the bare statement in `test.c` into a function and retain its control
   flow regression. Update the smoke instructions when the root changes.
2. Extend declarators, types, scopes, initializers, expressions and statements
   to C99, including aggregates, pointers, variably modified types, function
   calls and constant expressions. Pair each feature with semantic checks.
3. Complete preprocessing, include handling and macro source tracking.
   Exercise the integrated frontend on multi-header translation units.

Replace the `make tests` placeholder with real positive and negative fixtures.
Check semantic facts in dumps and diagnostic locations as well as exit codes.
Run the existing hashmap test separately from frontend fixtures. Compare
strict C99 acceptance with a host compiler where appropriate, not diagnostic
wording. No claim of full conformance from a subset passing.

## Later IR contract (proposed, not part of frontend implementation)

Lower to modules with globals and functions, explicit basic blocks and
terminators, typed values, conversions, calls and memory operations. For
example, `a && f()` branches around the call when `a` is false. Keep
address-taken objects in memory; promote eligible locals to SSA in a later
pass. Distinguish unknown call effects and volatile operations from pure
computations. Preserve source references for diagnostics.

Verify branch targets, terminators, operand types and definitions after
lowering and transformations; check dominance and merge inputs in SSA form.
Derive CFG edges from terminators and invalidate stale analyses after edits.
Do not design the opcode set around `IR_ADD` in `include/qcc/llir.h` or a
particular backend. Exact IR syntax, SSA construction, optimization passes,
ABI lowering and backend adapters are separate follow-up decisions.
