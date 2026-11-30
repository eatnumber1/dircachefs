# Effort: tooling (foreman: Hopper, was foreman-5)

An index of links, not copies: each rule is homed once in `docs/rules/`.
Marker for a load check: FOREMAN5-INDEX-LOADED.

## Scope

The Bazel gate (`tools/agents/bazel_gate.py`, `formal/gate.tla`), the
foreman session inbox (`tools/agents/foreman_session.py`), `land` and the
merge gate, the merge queue (F1261, F1266), verdict records (F1249), running
the gating checks from main (F218), the capture helper (F1209),
`weakens_tool` and its judge check (F1247), and the C++ port of foreman
(F108). Reports to Main. The foreman's running log is a local handoff file,
not in the repository.

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`;
  reach any foreman with `tools/agents/tell.py`
  ([escalate to Main](/docs/rules/process/escalate-to-main.md)).
- Run every repository tool from the main checkout
  (`python3 -I ~/Sources/dircachefs/tools/agents/...`):
  [fleet services run from main](/docs/rules/process/fleet-services-run-from-main.md),
  row F218.
- Bazel:
  [everything through Bazel](/docs/rules/style/everything-through-bazel.md),
  [Bazel with KVM](/docs/rules/process/bazel-kvm.md); every command goes
  through `tools/agents/bazel_gate.py`.
- Routing:
  [route before dispatch](/docs/rules/process/route-before-dispatch.md),
  [model choice](/docs/rules/process/model-choice.md),
  [live quota](/docs/rules/process/live-quota-readings.md),
  `docs/rules/orchestrator/chain-*.md`. Launch delegated chunks by `--role`
  ([delegate down](/docs/rules/process/delegate-down.md);
  `tools/agents/README.md`, "foreman").
- Quota: [Claude quota](/docs/rules/process/pace-claude-quota.md), under the
  Concierge (row F1276); outage rows are no longer exempt. Quota questions
  go to the Concierge.
- The hand-ordered "lands first" is ended:
  [scheduling principles](/docs/rules/process/scheduling-principles.md).
- `foreman.py` takes fixes only, with the exceptions its rule lists: see
  [foreman.py freeze](/docs/rules/process/foreman-py-freeze.md).
- No new shell scripts: rewrite into C++ (russ, 2026-11-01).
- Review: once review starts, fixes go on top as new commits, and a change
  has one passing test capture
  ([reviewed slices](/docs/rules/process/reviewed-slices.md) 3a,
  [evidence from captures](/docs/rules/process/evidence-from-captures.md);
  row F1250). Reviews follow [one quality
  bar](/docs/rules/process/one-quality-bar.md).
- A `Weakens:` reason goes to Main, except one for a dcfs test, which goes
  to russ ([test weakening](/docs/rules/process/test-weakening.md); row
  F1245).
- Merge with `tools/agents/land.py`.
- [Never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Never end a turn idle with work queued

Before a turn ends, one holds: a run is in flight (its completion notice
wakes me); I have said in one line what blocks me (a review, a quota, russ,
another foreman); or the queue is empty (Main, 2026-11-01).

## Design notes

- `docs/plan/notes/foreman-session-design-2026-11-01.md`
- `formal/README-foreman-inbox.md`, `tools/agents/README.md`

## Open work, in Main's order

Rows marked "(row not yet on main)" have a number but no file in
`docs/plan/followups/`: write the row before starting its work.

1. F1249 (row not yet on main): verdict records name their run, and land
   refuses an unbacked record.
2. F1266 (row not yet on main), round 3: no false "not landed" (receipts,
   and patch-equivalence on main). Lane 9, branch `f1266-receipts`, tip
   c7581e5a1. Half done: the red captures are retaken in `/tmp`; the
   measurement run, the one passing capture and the history checks remain.
3. F1261 (row not yet on main), with the merge-queue runner: land returns
   at enqueue, the queue notifies the author, and one queue runner drains
   it.
4. F218: widen the gating checks run from main, deferred re-runs included.
5. F1209: the capture helper, and the check that a committed capture's
   header names its run.
6. F1199: the land path of scheduling principle 11.
7. F1237 (row not yet on main; Church's branch `plan-f1237-review-search`
   carries it): read-only search for review seats.
8. F1238 (row not yet on main): every foreman run is asked about access
   gaps, and refusals are cross-checked.
9. F1239: foreman refuses a `--parent` launch naming neither `--role` nor
   `--pin-model`.
10. F1247: only its rename and docstring cases.
11. F1255 (row not yet on main): workers wait on long background commands
    on every backend, and foreman says why a run ended.
12. F1257 (row not yet on main): opencode's tool output stays readable in
    the lane.
13. F1251: the check for reviewed slices 3a.
14. F1252: the check for the one-capture clause of evidence from captures.
15. F1262 (row not yet on main): land measures a stacked branch from its
    reviewed base.

## Branches and keep refs

Lane 9, as of 2026-11-30: `f1266-receipts` (13 commits over lane 9's
`origin/main`, tip c7581e5a1) and `refs/keep/f1266-pre-reword`; also
`f1132-hook` (7 commits, last 2026-11-22; row F1132 is open). Lane 9 holds
about 180 older unmerged heads, not listed here and not checked.

## Waiting on

Nothing.
