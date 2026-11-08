# tests effort (current foreman: Hoare, was foreman-8): index

An index of links, not copies: rules are homed once. The owner's running log
of machine state is local and not in the repository.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| 1 | Tcl and SQLite testfixture built from pinned source | merged | F360 |
| 2a | Verdict: judge a dcfs run against the native run | merged | F360 |
| 2b | Guest test: run the files native and through dcfs | moved to external-suites (Hoare, 2026-11-07) | F360 |
| 2c | Group list of file-touching tests, known failures | moved to external-suites (Hoare, 2026-11-07) | F360 |
| 3 | Tier, shards, CI job, coverage note | moved to external-suites (Hoare, 2026-11-07) | F360 |
| F419 | Test that fails if GPL is linked, and its rule | merged | F419 |
| F420 | cthon04, nfstest vs knfsd re-exporting dcfs | moved to external-suites (Hoare, 2026-11-07) | F420 |
| F421 | libfuse race tests built from the pinned libfuse | moved to external-suites (Hoare, 2026-11-07) | F421 |
| F422 | dm-log-writes replay on the backing disk | moved to external-suites (Hoare, 2026-11-07) | F422 |
| F431 | One-copy rule: add russ's ABI words | queued | F431 |
| F432 | Check that fails on a prebuilt or mixed-ABI link | queued | F432 |
| F437 | Widen F419: licence in every Bazel rule, no LGPL in static | queued | F437 |
| F438 | Replace glibc in the static build | waits on Milner | F438 |
| F439 | libnuma comes in only through libfuse's io_uring module: goes with F440 | russ decides | F439 |
| F440 | libfuse: link dynamically or speak FUSE ourselves | russ decides | F440 |
| F444 | Check: no crontab, config or handoff names a scratch executable | queued | F444 |
| F445 | Port or delete cf_daily.sh and wake-orchestrator.sh | Main places | F445 |
| F446 | Port or delete Lamport's pool_lines.py | Lamport | F446 |

## Scope (russ, 2026-10-31)

"I want SQLite's tests running through dcfs as part of our testing regime. But
also I want to continue work on figuring out what tests are duplicated in
their bug finding value so we can stop running only those."

Main: "Mutants are estimations. I want soundness and proofs, not educated
guesses." So item 2 is the TLC model closure of `formal/dcfs.tla` under the
workload, with edges (state, action, state') as the unit.

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- Routing and quota: `docs/rules/process/route-before-dispatch.md`,
  `model-choice.md`, `pace-claude-quota.md`, `spend-perishable-quota.md`,
  `live-quota-readings.md`.
- `docs/rules/process/bazel-kvm.md`, `stop-on-denial.md`, `never-push.md`.
- TCG only surgically: `docs/rules/style/tcg-surgical.md` (branch `tcg-rule`,
  row F364).
- Land with `bazel run //tools/agents:land -- --lane N --branch B` through
  `tools/agents/bazel_gate.py` (`tools/agents/README.md`, "land"): one
  attempt; rebase if main moved.
- Before dispatching a review of a worker's branch, run
  `bazel test --config=fast //tools/...` through the gate on that tree; send
  failures back without a review.
- Never end a turn idle with work queued (Main, 2026-11-01): before it ends,
  a run is in flight (its completion notice wakes the foreman), or one line
  says what blocks (a review, a quota, russ, another foreman), or the queue
  is empty.
- Follow-up ids collide across foremen: this effort's rows are F360 and up;
  check for duplicates before landing.

## Design notes

- `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md` (item 1).
- `docs/plan/notes/nondeterministic-test-closure-design-2026-10-31.md` and
  `stress-short-ext4-closure-2026-10-31.md` (item 2; branch
  `subsumption-design`).

## Open rows

F361 closure, F362 CVE DEBIAN-CVE-2026-84243,
F363 large-tier duty, F364 TCG rule, F410 foreman index, F398 clean-checkout
usability, F411 pre-publication history check, F412 local CI through act,
F419 licence rule and no-GPL-link test, F366
citation slice 3, F367 review-findings ledger, F368 Yubaba check; also
F149 F172 F173 F179 F188 F189 F192 F304 F15 F88 F279 F296 F317
(`docs/plan/followups/`). F360 and F420-F422 (SQLite and the other external
suites) went to `docs/plan/efforts/external-suites/` (Hoare, 2026-11-07).

## Branches and keep-refs

- `sqlite-regime`: item 1 slice 1, Tcl and SQLite testfixture builds
  (`third_party/tcl`, `third_party/sqlite_src`); builds and its tests pass;
  in first review.
- `tcg-rule`, `subsumption-design`: unmerged.
- Merged: `checklist-findings` (608e2372).
- Keep-refs: `keep-matrix-mode-891c00f7` (withdrawn mutation matrix),
  `keep-wip-f304-edits`, `keep-wip-f304-foreman6` (superseded).

## Queue order

1 item 1 slice 1 build, review, land; 1b F412 local CI through act (trial,
then cron); 1c F410 foreman index; 2 `tcg-rule`; 3 citation slice 3 (F366);
4 CVE F362; 5 closure report F361; 6 large-tier F363; F389 (mutation ENOSPC,
branch `f389-disk`) before the repository goes public; 7 F296 rule; 8 doc
fixes from the Y8-1 fact check; 9 the older rows; last, F398 and F411
(catalog only, fix nothing).

## Waiting on

Nothing from others at present.
