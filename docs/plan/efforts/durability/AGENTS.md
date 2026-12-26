# Effort: durability (foreman: Gray, foreman-17; sub-foreman of Brooks)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| D1 24.9 | Extra root fsync only where the kernel needs it | landed (dc26bdb2b, 2026-11-08) | F297 |
| D2 24.10 | A backing probe in `formal/` can fail without answering | next, model first | F297 |
| D2b | Probes of an unlink's and a rename's lookups in `formal/`: a failed probe in a mutation's phase 1 replies the backing's own errno and leaves the mutation unstarted (the audit does not cover these sites yet: [the D2 audit](/docs/plan/notes/formal-probe-audit-2026-11-08.md) lists `CProbe` only; EIO is not assumed) | queued behind D2 | F297 |
| D2c | The readdir and `getdents64` probes: a partial `getdents64` failure records no listing and replies the error (the first open question of [the D2 audit](/docs/plan/notes/formal-probe-audit-2026-11-08.md)) | queued behind D2 | F297 |
| D2d | The probe of a recovered row (`ProbesDone` in `formal/dcfs_steps.tla`, `ProbeRow` in `formal/lifetime.tla`; `formal/ident.tla` already has the error outcome): recovery keeps the row dirty (the second open question of [the D2 audit](/docs/plan/notes/formal-probe-audit-2026-11-08.md)) | queued behind D2 | F297 |
| D3 24.8 | Idle ext4 journal abort and the sync contract | queued behind D2 | F297 |
| D4 24.7 | btrfs lookup-read-error on the minimum kernel; then 24.2's merge | queued behind D3 | F39 |

## Scope

Subject 2 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md):
durability, crashes and recovery, and the write-through protocol as its one
owner. Reports to Brooks (product). The brief, the restart point:
[brief.md](brief.md).

## Rules and rulings that bear on it

- Messages to Brooks, Main and other foremen: `docs/rules/index-foreman.md`.
- The protocol, code and tests indexes: `docs/rules/index-protocol.md`,
  `docs/rules/index-code.md`, `docs/rules/index-tests.md`.
- [Escalate to Main](/docs/rules/process/escalate-to-main.md);
  [slice table](/docs/rules/process/slice-table.md);
  [never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Where the work stands

- Plan entries: `docs/plan/phases/24-alpine-series-pins.md` (24.2, 24.7-24.10),
  `docs/plan/phases/25-style-convergence.md` (25.28c-f).
