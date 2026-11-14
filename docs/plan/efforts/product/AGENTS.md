# Effort: product (foreman: Brooks, foreman-15)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| P0 brief | This index and the brief, landed | merged 324b8fb5 | F297 |
| P1 split | The subject split of dcfs product work: seven subjects, sub-foremen and their order | merged 324b8fb5: approved by Main 2026-11-05 with changes, in [the note](/docs/plan/notes/product-subject-split-2026-11-05.md) | F297 |
| P2 durability brief | The durability sub-foreman's brief in the repository, registered under Brooks | merged 84105da6: [durability](/docs/plan/efforts/durability/AGENTS.md), Gray (foreman-17) | F297 |
| P3 launch | Liskov becomes the namespace sub-foreman; Brooks launches durability (Lamport launches and tracks it) | running: Gray launched by Lamport and working on D1 (24.9) since 2026-11-07 01:23Z; Liskov made namespace sub-foreman by Brooks, the brief merged 63d611a8d: [namespace](/docs/plan/efforts/namespace/AGENTS.md) | F297 |
| P4 model split | 12.26 item 5: split `formal/dcfs.tla` into dependency-specific modules, Brooks's first model step | merged 1bad137c: S1, the cut ([design](/docs/plan/notes/dcfs-tla-split-2026-11-06.md)); later moves (S2+) belong to the subject owners, when needed | F297 |
| P5 performance | Subject 7's first deliverable: what to measure, against which bounds, which bounds the model states first, and the order of the steps | merged a1be6888d: [the note](/docs/plan/notes/performance-measurement-2026-11-06.md); next 25.28f.1 (a worker writes the benchmark, Brooks runs it in a guest), waiting for the Bazel hold to lift | F297 |
| P6 phase 25 order | Brooks orders the phase 25 conversions until a clang-tooling foreman exists: 1) now, narrow: 25.113, 25.66, then 25.114's annotations and warnings (its matcher with Backus's S5 on 25.160c's tooling); 2) after 25.147's rewrite runner: 25.141, 25.145 (F83), 25.146 (F84), the 25.103 sweep; 25.16, 25.20 and 25.25 stay parked; 3) in M2: 25.41, one library per slice, sequenced around Liskov and Gray in `backing.cc` and `dir_cache_fs.cc`, then 25.42, 25.35 to 25.38, 25.116; 4) F176 after F169, 26.11 after 25.2 | running: 25.113 in lane 32, round 1 reviews FIX (a test-side transition replaces `test --copt`), its fix run waits for the Bazel hold | F297 |
| P7 sub-foremen | Identity (Saltzer) and kernel boundary with file semantics (Ritchie): briefs in the repository, registered under Brooks; Lamport launches them, admission admits their work (Main's go to Brooks by message, 2026-11-07: "Identity and kernel-boundary sub-foremen: go, as you planned") | in review: [identity](/docs/plan/efforts/identity/AGENTS.md), [kernel boundary](/docs/plan/efforts/kernel-boundary/AGENTS.md) | F297 |
| P8 12.16a | `formal/Ideal.tla` and the refinement mapping, Brooks's own: a0 the SibylFS Lem reading pin, the definitions per operation and the module interface (a research note, fact-checked), then an Opus 5.5 high review of the design; a1 the skeleton and rename; a2 the other mutations; a3 the reads, readdir and the expected-red `atomicity_eagain` config; a4 open's other flags | in review: a0 on `step-12.16a0` (fact check MERGE; design review GO WITH CHANGES, folded into the 12.16a entry) | F297 |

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
