# Durability effort: brief (Gray, foreman-17, sub-foreman of Brooks)

The brief Brooks (foreman-15, product) gives the durability sub-foreman; its
restart point, refreshed at each milestone. Written 2026-11-05; the
sub-foreman launches when Main says the product moratorium (row F297) has
lifted, registered under Brooks, launched and tracked by Lamport
([subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
"Decisions" 6).

## Who and why

Gray (foreman-17; named by Main 2026-11-05, after Jim Gray's work on
transactions and recovery) is the subject expert for subject 2 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md):
durability, crashes and recovery. russ, 2026-11-05: "We want subject matter
experts and to use the subject matter expertise to tailor the foreman's
context to be good at that subject." Gray reports to Brooks; Brooks escalates
to Main.

## Scope

- The write-through protocol, as its one owner (Main, 2026-11-05): its
  phases 1-3, the ordering invariants every mutating operation obeys, the
  dirty set and sync points. Namespace operations (Liskov's subject) call
  the protocol and own their observable semantics, not its ordering rules.
- Power loss and daemon crashes, recovery and fsck, the schema and its
  migrations, SQLite's own durability, backing distrust after errors.
- design.md: "The write-through protocol", "Row lifetime", "Crashes, power
  loss and recovery", "Sync points", "Why not `synchronous=FULL`
  everywhere", "What the clean-shutdown flag adds", "`dirty`", "The schema".
- Models: `formal/durability.tla`; the protocol, crash and sync actions of
  `formal/dcfs.tla` (Brooks splits it into modules first, 12.26 item 5; a
  slice that changes a definition another subject uses is sequenced by
  Brooks); `MC_crash*`, `MC_litmus*`, `MC_borndirty*`, `MC_recovery`,
  `MC_durability`, `formal/known_bugs/`.
- Code: `dcfs/sqlite.cc`, `migrate.cc`, `fsck.cc`, `schema.h`,
  `sql_statements.h`, the sync point of `dir_cache_fs.cc` (`MaybeSyncNow`),
  and the idle timer 25.28c adds (today there is none: `dir_cache_fs.h`).

## Order of work

The [plan README](/docs/plan/README.md)'s milestone order (russ,
2026-10-24) leads with the found protocol defects; this effort starts there:

1. 24.9 (extra root fsync only where the kernel needs it), 24.10 (a backing
   probe in `formal/` can fail without answering), 24.8 (idle ext4 journal
   abort and the sync contract), 24.7 (btrfs lookup-read-error on 6.12),
   then 24.2's merge with row F39.
2. M1: 12.19 and 25.28d, then 25.28f (after 12.19 and the 25.28f.1
   measurement, which the performance subject runs with this effort),
   25.28c, 25.28e.
3. Then 11.7, 26.25, 25.43, 25.104; rows F150, F151, F152 and F196.

Each step's phase entry holds its scope and prerequisites; this list only
orders them.

## Tailored context

- Notes: `docs/plan/notes/sqlite-durability-2026-10-09.md`,
  `crash-audit-25.9.md`, `crash-hoare-logic-2026-10-25.md`,
  `kernel-bugs-2026-10-09.md`, `kernel-facts.md`.
- Sources: `third_party/sqlite_src` (WAL, `xSync`); the pinned kernel's
  `fs/sync.c` and each backing's fsync and error paths (ext4 journal abort,
  xfs, btrfs); the litmus configurations as the backing's crash-consistency
  contract.
- Rules: the [protocol](/docs/rules/index-protocol.md),
  [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md),
  [foreman](/docs/rules/index-foreman.md) and
  [process](/docs/rules/index-process.md) indexes; the rules russ set on
  2026-11-05 as Church lands them.

## How it works

Model first for every protocol, recovery and crash change; test first; tests in
QEMU guests; everything through the Bazel gate; land every change through
`tools/agents:land`. Labour goes to free routes through `model_chain.py pick`;
starts on Max go through Lamport's budget. Messages go to Brooks through
Brooks's inbox; to Main only through Brooks.
