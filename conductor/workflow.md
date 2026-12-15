# Workflow

## TDD Policy

Flexible. Tests are recommended for complex logic and are not required before
implementation. Every compiler phase still gets its own tests once it exists
(product goal 2).

## Commit Strategy

Conventional Commits: `feat:`, `fix:`, `refactor:`, `docs:`, `test:`,
`chore:`. One logical change per commit; no drive-by reformatting mixed in.

## Code Review

Optional. Self-review is sufficient; there is no mandatory review gate.

## Verification

No manual verification checkpoints. Verification is automated:

- `make -B` after any header or build-flag change (the Makefile tracks
  neither).
- `make tests` for the frontend suite.
- Smoke test: `./qcc test.c` from the repo root. Expect an AST starting with
  `NODE_TRANSLATION_UNIT`, then `NODE_FUNCTION main`, `NODE_WHILE`, `NODE_IF`
  and `NODE_RETURN` in that order — not an executable. On failure `qcc` prints
  nothing on stdout, writes `path:line:column: error: ...` on stderr and exits
  with a positive status. Check the output, not just the exit status.

Phase gates are not interactive: continue through phases automatically and
report results instead of asking for approval.

## Task Lifecycle

1. Define the scope of the change and its acceptance evidence.
2. Implement in the owning module; keep the diff minimal.
3. Run focused checks for that scope.
4. Run the broad suite (`make -B && make tests`) once on the reconciled state.
5. Commit with a Conventional Commit message.

## Diff Hygiene

- Keep diffs minimal: no drive-by reformatting or cosmetic churn in edited
  files. Report a needed reformat separately instead of mixing it into a
  commit.
