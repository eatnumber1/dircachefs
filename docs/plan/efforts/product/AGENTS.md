# Effort: product (foreman: Brooks, foreman-15)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| P0 brief | This index and the brief, landed | merged 324b8fb5 | F297 |
| P1 split | The subject split of dcfs product work: seven subjects, sub-foremen and their order | merged 324b8fb5: approved by Main 2026-11-05 with changes, in [the note](/docs/plan/notes/product-subject-split-2026-11-05.md) | F297 |
| P2 durability brief | The durability sub-foreman's brief in the repository, registered under Brooks | merged 84105da6: [durability](/docs/plan/efforts/durability/AGENTS.md), Gray (foreman-17) | F297 |
| P3 launch | Liskov becomes the namespace sub-foreman; Brooks launches durability (Lamport launches and tracks it) | running: Gray launched by Lamport and working on D1 (24.9) since 2026-11-07 01:23Z; Liskov made namespace sub-foreman by Brooks, [namespace](/docs/plan/efforts/namespace/AGENTS.md) | F297 |
| P4 model split | 12.26 item 5: split `formal/dcfs.tla` into dependency-specific modules, Brooks's first model step | merged 1bad137c: S1, the cut ([design](/docs/plan/notes/dcfs-tla-split-2026-11-06.md)); later moves (S2+) belong to the subject owners, when needed | F297 |

## Scope

The product itself: coherence of `docs/design.md`, `docs/philosophy.md`, the
TLA+ model family under `formal/` and the behave-like-the-backing contract; the
order of product work across the plan phases; design conflicts between subjects;
the subject sub-foremen. Reports to Main. The product moratorium (F297) lifted
2026-11-06. The brief, the restart point: [brief.md](brief.md).

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`.
- The protocol, code and tests indexes: `docs/rules/index-protocol.md`,
  `docs/rules/index-code.md`, `docs/rules/index-tests.md`.
- [Escalate to Main](/docs/rules/process/escalate-to-main.md);
  [slice table](/docs/rules/process/slice-table.md);
  [never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Where the work stands

- [Subject split and Main's decisions](/docs/plan/notes/product-subject-split-2026-11-05.md)
- [P6 trial evidence packet](/docs/plan/notes/p6-trial-evidence-2026-11-04.md)
- The plan: `docs/plan/README.md`, `docs/plan/phases/`.
