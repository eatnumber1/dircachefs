# Effort trial: the P6 rename tests (an index of links)

Owner: Liskov (foreman-7). The running log of machine state is the
owner's local handoff; nothing in it is needed to contribute.

## Scope
The P6 trial: rename tests, model first, then tests.
- Design note (approved, rulings Q1-Q8):
  [p6-rename-tests-design](/docs/plan/notes/p6-rename-tests-design-2026-10-31.md)
- Evidence for S1:
  [p6-s1-evidence](/docs/plan/notes/p6-s1-evidence-2026-11-01.md)
- Slices: S1 model (merged, 2573f747). Next: S3 (T4 unit errno cases and T1
  errno differential guest test, folds F134), S4 (T1 shapes), S5 (T2 observer),
  S6 (T3 crash), W (whiteout fix, F321, overlayfs guest), E (ENOSPC/EDQUOT,
  F330), S7 (two-directory model, F331), and the F226 btime design note (F332)
  that goes to Main before any code.
- Each slice: test first, QEMU tests, mutation and coverage evidence, a
  deciding review, then merge.

## Rulings that bind the effort
- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- The shell ratchet never shapes a design: rewrite the shell a change touches
  into C++ (russ, 2026-11-01).
- Atomicity comes from dcfs's own ordering, not the kernel directory lock
  (`KernelDirLock = FALSE` is the main model configuration). An unbounded
  model retry replaces EAGAIN.
- "I'd rather review slowly for free than quickly for not-free" (russ,
  2026-11-01).
- A deciding review whose findings are only nits or docs merges on the fixes
  with no new round. Opus on Max reviews only protocol, formal-model,
  concurrency or guard steps.
- Prefer small merges. Never push.

## Never end a turn idle with work queued
Before a turn ends, one holds: (a) a run is in flight, whose completion
wakes me; (b) one line says what blocks me (a review, a quota, russ,
another foreman); or (c) the queue is empty (Main, 2026-11-01).

## Rules and routing
[process index](/docs/rules/index-process.md),
[spend-perishable-quota](/docs/rules/process/spend-perishable-quota.md),
[route-before-dispatch](/docs/rules/process/route-before-dispatch.md).
Pick workers with `tools/agents/model_chain.py pick CHAIN`; merge with the
`land` command (`tools/agents/README.md`).

## Open rows (docs/plan/followups.tsv)
F329 (P6 slices), F330 (E), F331 (S7), F332 (F226), F333 (io_uring ring
ownership, design choice open), F326 (KernelDirLock docs, due now), F321 (W),
F134 (folds into S3 and E), F318 (test timeouts).

## Branches
`step-P6-1` merged. S3 goes on a new `step-P6-3` from the current main.

## Waiting on
S3a worker run (T4 unit cases) in lane-16; free routes hit 429 and
free-limit, so the run is on Yubaba.
