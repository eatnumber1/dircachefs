# Effort: kernel boundary (foreman: Ritchie; sub-foreman of Brooks)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| K1 F605 | Record the second sighting in the row; check whether the ERROR line is a reply the kernel no longer waits for (`fuse_reply_err` returning ENOENT) against the pinned kernel and libfuse; if so, red test first, then that reply is not logged at ERROR | queued: first, from launch | F605 |
| K2 17.2f, 17.2g | M1's file-semantics steps | queued behind K1, when their entries' prerequisites have merged | F297 |
| K3 12.20a, 12.20b | M1's kernel-cache model and its trace | queued, until 12.16a, 12.27 items 1-3, 25.28b and 24.2 have merged | F297 |
| K4 26.40a-c | Kernel-boundary M1 steps after 12.20a | queued behind K3 | F297 |
| K5 F70 | The xattr errno fold | queued | F70 |
| K6 F169 | The FUSE stack depth (after main is green; touches INIT and passthrough) | queued | F169 |
| K7 26.39 | Its M1 step after 25.10c and 25.28c (the plan README's milestone list) | queued, until 25.10c and 25.28c have merged | F297 |

## Scope

Subjects 4 and 5 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
which share one sub-foreman: the kernel boundary (caches, flags and
requests) and file contents, attributes and credentials. Reports to Brooks
(product). The brief, the restart point: [brief.md](brief.md).

## Rules and rulings that bear on it

- Messages to Brooks, Main and other foremen: `docs/rules/index-foreman.md`.
- The protocol, code and tests indexes: `docs/rules/index-protocol.md`,
  `docs/rules/index-code.md`, `docs/rules/index-tests.md`.
- [Escalate to Main](/docs/rules/process/escalate-to-main.md);
  [slice table](/docs/rules/process/slice-table.md);
  [never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Where the work stands

- Plan entries: 12.20a-c in
  `docs/plan/phases/12-formal-model-and-trace-validation.md` (12.20a's
  prerequisites at its entry); 17.2d, 17.2f, 17.2g and 17.5 in phase 17
  (17.2e merged `26bf55c1`); 26.39, 26.40a-c
  and 26.42 in phase 26; 23.12, 23.15, 23.17, 23.19; 25.10c, 25.11, 25.40,
  25.46a-c, 25.74, 25.75, 25.132; 12.27d; 18 and 24.3 (M4).
