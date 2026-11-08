# Effort: identity (foreman: Saltzer; sub-foreman of Brooks)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| I1 phase 14 | Reconcile phase 14's closure: the README says "planned" where the phase file describes 14.3 as built; one state per step, each with its evidence | queued: first, from launch | F297 |
| I2 F486 | Shrink `MC_ident_stubs` (1,362,097 distinct states, 6.3 times its count before the btime cells, as row F486 records on 2026-11-04) | queued behind I1; take the row over from Liskov | F486 |
| I3 14.9, 14.11 | The open phase 14 steps, in the order I1 leaves | queued behind I2 | F297 |
| I4 23.13a-c | Boundary stubs for submounts and subvolumes, required for M3 | queued behind I3 | F297 |
| I5 F323 | dcfs on overlayfs as a backing (research first) | queued, after I4 | F323 |

## Scope

Subject 3 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md):
identity. Reports to Brooks (product). The brief, the restart point:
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

- Plan entries: `docs/plan/phases/14-identity-from-backing-fs.md` (14.10b
  is M4); 23.13a-c in `docs/plan/phases/23-semantics-gaps.md`; 15.3 and 15.4
  in `docs/plan/phases/15-mount-dcfs-wrapper.md`; 13.5 (shelved on a kernel
  patch) in `docs/plan/phases/13-connected-backing-fds.md`; phase 16 (M4),
  `docs/plan/phases/16-reject-casefold-and-encrypted-dirs.md`.
- The btime fix (F332, slices S4, S2 and S7) merged under Liskov, last
  commit `2246877d2`; its design note and rulings R1-R10 are this effort's
  context. Liskov closes rows F332 and F226 when the F332 rows land; they
  stay Liskov's.
