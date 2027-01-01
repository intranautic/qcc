# Ownership Wave 1 Progress

Branch: `refactor/ownership-wave-1`

Requested worker model resolved through model catalog:
`opencode-go/deepseek-v4.1-flash#high` (DeepSeek V4.1 Flash 1214).

## Baseline

`make -s -j4 check` passed before structural edits, including 34 E2E tests.
Octal source/test hashes verified unchanged after audit.

## Decisions

* User approved first wave and requested parallel subagents using the model above.
* Work on a new branch in the existing workspace; do not move or discard dirty
  octal edits. Workers own disjoint source files and independent test outputs.
* Shared-workspace workers must not commit or rebuild shared `qcc` concurrently.
  Integration and fresh review happen after worker edits finish.
* Existing design approval is sufficient to dispatch these bounded tasks;
  implementation plan makes that design concrete without reopening approval.
* No correctness fixes are bundled into this refactor wave.
* User directive (post-dispatch): after Task 3 returns — task review, then
  integration gates — move all working-tree changes to `main`, commit and
  push to `origin/main`, and do all further work on `main`. Branch guard
  satisfied: user explicitly named main. Sequence keeps main clean until
  verification passes; landing on main is the user's call, already given.
* Design review clarified preservation: successful outputs retain current
  creation modes (link `0777 & ~umask`, other files `0666 & ~umask`); failed
  outputs preserve the old destination's content and mode. Target temporaries
  remain adjacent and have exactly one abort owner, even with `--keep-temps`.
* Object queries remain usable after sticky errors without changing diagnostics.
  Lowering retains already-aligned skips; compare complete object bytes and
  metadata, not just section payloads. Both clarifications sent to workers.
* Sanitizer inventory includes preprocessing, object and lowering probes, but
  omits the assembler probe. Do not claim assembler sanitizer coverage from
  the standard sanitizer runner alone.

## Tasks

- [ ] Task 1: preprocessor internal contract — COMPLETE. Implementer DONE
      (`ses_d2fc75e27ffe4bMMKsxG2jXpli`); review Approved, spec compliant,
      zero findings (reviewer `ses_d2fc1495bffe5t43IJ0cDNZxnx`). Reviewer
      cannot-verify item (runtime probe evidence) resolved via integration
      gate: `make check` re-runs full frontend/E2E suites.
- [ ] Task 2: object-owned section sizes — COMPLETE. Implementer DONE
      (`ses_d2fc75cffffeyPqshn1zQGc3i5`); review Approved, spec compliant
      (reviewer `ses_d2fc14906ffeKn4dzCSuc0NPC6`; one Minor: generic query
      error text at `src/x86_lower.c:123`, no change required). Reviewer
      cannot-verify item resolved from report: golden comparison hashed whole
      output files (headers + alignment metadata included), `test_x86_asm` ok.
- [ ] Task 3: driver output lifecycle — COMPLETE. Implementer
      `ses_d2fc75cfeffeHPjRETL7WMEznO` DONE_WITH_CONCERNS (only concern:
      native Windows untested — recorded limit, not a defect). Reviewer
      `ses_d2fbbc10effe93dyK0UUlEUlee` (opencode-go/deepseek-v4.1-flash#high):
      Spec compliant ✅, APPROVED, zero Critical/Important. Four Minors parked
      as polish (idempotent pre-goto abort redundancy; begin aliases output
      param with struct field; indirect `planned_output_path(config,NULL,..)`
      usage under `if (config->output)`; `base==0` no-chmod sentinel unnamed).
      Cannot-verify items: builds/tests claimed in report accepted as evidence
      per cannot-verify policy; integration `make check` re-runs all suites;
      staging must exclude other workers' files (controller commits per-task).
- [x] Independent task reviews. Tasks 1-3 all APPROVED; no Critical/Important
      findings anywhere; seven Minors parked as polish (task 2: one; task 3:
      six, see task 3 ledger line).
- [x] Integration verification. `make -s -j4 check` exit 0, 38 E2E tests OK
      (34 baseline + 4 new task-3 characterization tests); `make sanitize-check`
      exit 0 (ASan/UBSan units incl. x86_object/x86_lower, frontend, negative,
      multi-TU, E2E; inventory still omits assembler probe); `git diff --check`
      exit 0; octal file hashes verified preserved pre-commit.
- [x] Wave landed on `main` per user directive: five commits 6dd4176..b6d2750
      (octal fix, preprocess, x86 sizes, driver, docs), pushed to origin/main.
      Working tree clean on `main`; all further work happens on `main`.
      Deferred correctness fixes remain separate future work: run_ir checker
      empty-first-function bug; `-c -x c` derived-output input collision.
