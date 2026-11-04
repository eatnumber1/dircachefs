# Effort trial: the P6 rename tests (an index of links)

Owner: Liskov (foreman-7). The running log of machine state is the
owner's local handoff; nothing in it is needed to contribute.

## Scope
The P6 trial: rename tests, model first, then tests.
- Design note (approved, rulings Q1-Q8):
  [p6-rename-tests-design](/docs/plan/notes/p6-rename-tests-design-2026-10-31.md)
- Evidence for S1:
  [p6-s1-evidence](/docs/plan/notes/p6-s1-evidence-2026-11-01.md)
- Slices: merged: S1 model (2573f747), S3a (1162a8c0), S3b (eaf0b839), the
  F332 btime design note (2d2fa21b), S7 two-directory model (5253c0aa) and
  F332 S0a, the btime identity model (c8d895e5). In flight: S4 (T1 shapes,
  lane-16, `step-P6-4`). Next: F332 S0b (IdentTrace) and its fix slices, each
  with the red test as its first commit; S5 (T2 observer), S6 (T3 crash),
  W (whiteout fix, F321, overlayfs guest), E (ENOSPC/EDQUOT, F330).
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
F329 (P6 slices), F330 (E), F332 (F226), F333 (io_uring ring
ownership, design choice open), F326 (KernelDirLock docs, due now), F321 (W),
F134 (folds into S3 and E), F318 (test timeouts).

## Branches
`step-P6-4` (S4, lane-16) is in review. Later slices go on new `step-P6-N`
branches from the current main.

## Waiting on
S4's third style review, then its land. Guest tests run only from my own
shell: the workers' sandboxes have no `/dev/kvm`.
