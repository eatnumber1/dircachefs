# External-suites effort: brief (McKeeman, foreman-21, sub-foreman of Hoare)

The brief Main gave McKeeman on 2026-11-07, with russ's approval (russ,
reported by Main, 2026-11-07: "Yes to all"); the restart point, refreshed at
each milestone. It splits the external test suites out of Hoare (foreman-8,
tests), whose queue had grown too large for them. McKeeman is named after
William McKeeman, who named differential testing: running the same tests
against a reference and the system under test and comparing.

## Why

russ, 2026-10-31: "I want SQLite's tests running through dcfs as part of our
testing regime." And the project's rule that [dcfs behaves like its
backing](/docs/rules/design/behave-like-backing.md):
results and behaviour over time match the backing filesystem, only faster.

## Subject: external test suites run through dcfs, judged against native

- **SQLite's own test suite (F360), first.** Slices 1 (Tcl and SQLite
  testfixture from pinned source), 2a (the verdict) and 2b-i (the
  sqlite_rootfs image, bc30ab69) are merged. Next is **2b-ii, the guest test
  that runs the files native and through dcfs** ([spec](/docs/plan/notes/sqlite-guest-test-spec-2026-11-07.md)), then 2c
  (the group list of file-touching tests and known failures, which also stages
  `ext/*/test`) and 3 (tier, shards, CI job, coverage note). Design:
  `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`; survey: F279.
- Then, in an order justified by what each catches: F420 (cthon04 and
  nfstest against knfsd re-exporting dcfs), F421 (libfuse race tests from the
  pinned libfuse), F422 (dm-log-writes replay on the backing disk).

Hoare keeps tests generally (the cold-boot test, mutation testing,
test-weakening, the other test rows). The handover of these rows is agreed
with him through his inbox; anything he has mid-slice stays his until it
lands. Gray (foreman-17, durability) and Liskov (foreman-7, namespace) are
the product subjects whose bugs these suites will find: findings go to them in
their subjects.

## How to work

- Test first; tests run in QEMU guests; everything through the Bazel gate
  (`bazel_gate.py`, never a bare bazel); knowable, not statistical: a dcfs
  result that differs from native is a finding to explain, never a flake to
  retry; no timers or retry loops in checked-in code.
- Authoring on Gemini (Argon medium for quality, above medium only as model
  choice allows; Flash for bulk); deciding reviews by Opus with a Gemini
  first pass; Sonnet for judgment. Max starts go through admission.
- Numbered lanes russ has trusted, handed out by Lamport (foreman-11); never
  create a checkout. Run agent tools from main, not from a lane's tree.
- Reading: `AGENTS.md`; `AGENTS.local.md`; `docs/philosophy.md`;
  `docs/rules/index-foreman.md`, the tests and process indexes; the design
  note; `docs/plan/efforts/tests/AGENTS.md`; followups rows F279, F360, F420,
  F421, F422.
- Messages: escalate to Hoare; to Main only for russ-only items, priority
  conflicts, restarts and ownerless failures, and answers to Main's own
  questions. Replies go through `tools/agents/foreman_session.py` or
  SendMessage, never only as turn text. No acknowledgements or progress to
  Main. End every turn with a run in flight, a stated blocker, or an empty
  queue.
- Standing rules: land every change; never push; never print keys; stop and
  report on a permission denial (comply-type refusals are the foreman's to
  settle); measure, don't estimate.
