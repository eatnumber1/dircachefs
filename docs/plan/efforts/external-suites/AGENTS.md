# Effort: external-suites (foreman: McKeeman, foreman-21; sub-foreman of Hoare)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| 2b-i | SQLite rootfs: testfixture, Tcl library, test files | author run waits on admission; WIP on branch sqlite-rootfs | F360 |
| 2b-ii | Guest test: run SQLite's test files native and through dcfs | queued behind 2b-i | F360 |
| 2c | Group list of file-touching SQLite tests, known failures | queued behind 2b-ii | F360 |
| 3 | SQLite tier, shards, CI job, coverage note | queued behind 2c | F360 |
| F420 | cthon04, nfstest vs knfsd re-exporting dcfs | queued | F420 |
| F421 | libfuse race tests built from the pinned libfuse | queued | F421 |
| F422 | dm-log-writes replay on the backing disk | queued | F422 |
| 1 | Tcl and SQLite testfixture from pinned source | merged | F360 |
| 2a | Verdict: judge a dcfs run against the native run | merged | F360 |

## Scope

External test suites run through dcfs and judged against the native run on
the backing (russ, 2026-10-31: "I want SQLite's tests running through dcfs as
part of our testing regime"). A dcfs result that differs from native is a
finding to explain, never a flake to retry. Split out of the tests effort
(Hoare) on 2026-11-07; Hoare keeps the other test rows. The brief, the restart
point: [brief.md](brief.md); slice 2b's spec: [2b-spec.md](2b-spec.md).

## Rules and rulings that bear on it

- Messages to Hoare, Main and other foremen: `docs/rules/index-foreman.md`.
- The tests, code and process indexes: `docs/rules/index-tests.md`,
  `docs/rules/index-code.md`, `docs/rules/index-process.md`.
- [Escalate to Main](/docs/rules/process/escalate-to-main.md);
  [slice table](/docs/rules/process/slice-table.md);
  [never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Where the work stands

- Design: `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`; survey
  F279. Parent index: `docs/plan/efforts/tests/AGENTS.md`.
