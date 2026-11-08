# Effort: tooling (foreman: Hopper, was foreman-5)

An index of links, not copies: each rule is homed once in `docs/rules/`.
Marker for a load check: FOREMAN5-INDEX-LOADED.

## Scope

The Bazel gate (`tools/agents/bazel_gate.py`, `formal/gate.tla`), the
foreman session inbox (`tools/agents/foreman_session.py`), `land`, the merge
gate, and the C++ port of foreman (F108). Reports to Main. The foreman's
running log is a local handoff file, not in the repository.

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- Bazel:
  [everything through Bazel](/docs/rules/style/everything-through-bazel.md),
  [Bazel with KVM](/docs/rules/process/bazel-kvm.md); every command goes
  through `tools/agents/bazel_gate.py`.
- Routing:
  [route before dispatch](/docs/rules/process/route-before-dispatch.md),
  [model choice](/docs/rules/process/model-choice.md),
  [live quota](/docs/rules/process/live-quota-readings.md),
  [pace Claude quota](/docs/rules/process/pace-claude-quota.md),
  `docs/rules/orchestrator/chain-*.md`. Free routes first, then Yubaba, agy,
  Max; Opus on Max authors only protocol, formal-model, concurrency and
  guard steps; reviews follow [one quality
  bar](/docs/rules/process/one-quality-bar.md).
- `foreman.py` is frozen (rule `foreman-py-freeze`); new behavior goes into
  the C++ foreman.
- No new shell scripts: rewrite into C++ (russ, 2026-11-01).
- Merge with `tools/agents/land.py`; fixes are re-reviewed as
  [reviewed slices](/docs/rules/process/reviewed-slices.md) says.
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

1. gate-persistent (step-gate-persistent; keep ref keep-step-gate-persistent).
2. Clerk-queue removal and the keep-clerk-batch-triage fix-up.
3. F108 slices 2, 2b, 3-7 (slice 2 needs Monitor in the tool list; the fast
   tier before review goes into the worker-round slice, F377), then F319, F327.
4. Rows in `docs/plan/followups.tsv`: F334-F343, F370, F373, F374, F377,
   F388, F416 (escalation parity for agy and opencode); triage rows F82, F148.
5. Merged 2026-11-01/02: gate-fair, wait-on-any, inbox, land, docs-are-code,
   compact, the land F218 advice, read_ci --repo, the escalation tools
   (F391), the pinned-guides split.

## Branches and keep refs

keep-gatefair8-e5deeb69 and earlier gate-fair refs; keep-step-gate-persistent.

## Waiting on

Main for reordering; Lamport (was foreman-11) for Yubaba results
(Y5-1 to Y5-4).
Do not message foreman-6 (retired) or Floyd (was foreman-10, paused
until 2026-11-06).
