# Effort: namespace (foreman: Liskov, foreman-7; sub-foreman of Brooks)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

The P6 and F332 slices keep their ids. Merged before this effort began
(the [trial evidence packet](/docs/plan/notes/p6-trial-evidence-2026-11-04.md),
section 1): S1, S3a, S3b, S4 `c31cdb219`, S5 `d91e16c3a`, S7, and F332's
design note, S0a, S0b `5b0a94b27`, S6 and S1 `bcb5c3f85`.

| Slice | What it does | State | Row |
|---|---|---|---|
| F332-S4 | btime representation, schema v7 (T14-T19 red first) | merged `ce2ef9f27` | F332 |
| F332-S2 | btime refresh and comparison (T1-T13, T21-T25, T27, T28) | merged `4a3068e4` | F332 |
| F332-S7 | btime seam case C7 (T20) | merged `2246877d2` | F332 |
| P6-S6a | T3 crash, directory move | in review (`step-P6-6`) | F329 |
| P6-S6c | T3 crash, EXCHANGE cases | queued | F785 |
| P6-W | Whiteout fix (overlayfs guest) | queued | F321 |
| P6-E | ENOSPC and EDQUOT during a rename | queued | F330 |

## Scope

Subject 1 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
namespace and directory operations, and identity (subject 3) until it has its
own sub-foreman. Reports to Brooks (product). The brief, the restart point:
[brief.md](brief.md).

## Rules and rulings that bear on it

- Messages to Brooks, Main and other foremen: `docs/rules/index-foreman.md`.
- The protocol, code and tests indexes: `docs/rules/index-protocol.md`,
  `docs/rules/index-code.md`, `docs/rules/index-tests.md`.
- [Escalate to Main](/docs/rules/process/escalate-to-main.md);
  [slice table](/docs/rules/process/slice-table.md);
  [never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).
- The trial's rulings still bind: the [trial index](/docs/plan/efforts/trial/AGENTS.md),
  "Rulings that bind the effort".

## Where the work stands

- Plan entries: `docs/plan/phases/22-cancellation.md` (22.7),
  `docs/plan/phases/12-formal-model-and-trace-validation.md` (12.9, 12.16a).
- Rows: F321, F322, F329, F330, F332, F785, F134, F160, F475, F487.
