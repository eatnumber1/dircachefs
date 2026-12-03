# Effort: tooling (foreman: Hopper, was foreman-5)

An index of links, not copies: each fact has one home, and this file links
it. Marker for a load check: FOREMAN5-INDEX-LOADED.

## Scope

The Bazel gate (`tools/agents/bazel_gate.py`, `formal/gate.tla`) and its
`capture` subcommand, the capture helper (F1209), the foreman session inbox
(`tools/agents/foreman_session.py`), `land` and the merge gate
(`tools/agents/land.py`, `tools/agents/merge_lane.py`), the merge queue
(`tools/agents/merge_queue.py`), verdict records
(`tools/agents/review_verdict.py`), the history checks (`tools/weakens.cc`,
`tools/test_first.cc`), and the C++ port of foreman (F108). Reports to
Main.

## Rules that bear on it

- Messages to Main and other foremen:
  [foreman index](/docs/rules/index-foreman.md),
  [escalate to Main](/docs/rules/process/escalate-to-main.md).
- Where tools run:
  [fleet services run from main](/docs/rules/process/fleet-services-run-from-main.md).
- Bazel:
  [everything through Bazel](/docs/rules/style/everything-through-bazel.md),
  [Bazel with KVM](/docs/rules/process/bazel-kvm.md),
  [every Bazel client through the
  gate](/docs/rules/process/every-bazel-client-through-the-gate.md).
- Routing and delegation:
  [route before dispatch](/docs/rules/process/route-before-dispatch.md),
  [model choice](/docs/rules/process/model-choice.md),
  [delegate down](/docs/rules/process/delegate-down.md),
  `docs/rules/orchestrator/chain-*.md`.
- Quota: [Claude quota](/docs/rules/process/pace-claude-quota.md),
  [live quota](/docs/rules/process/live-quota-readings.md).
- Order of work:
  [scheduling principles](/docs/rules/process/scheduling-principles.md).
- `foreman.py`: [foreman.py freeze](/docs/rules/process/foreman-py-freeze.md).
- Shell: [C++ over shell](/docs/rules/style/cpp-over-shell.md).
- Review and merge:
  [reviewed slices](/docs/rules/process/reviewed-slices.md),
  [evidence from captures](/docs/rules/process/evidence-from-captures.md),
  [test weakening](/docs/rules/process/test-weakening.md),
  [one quality bar](/docs/rules/process/one-quality-bar.md).
- [Never push](/docs/rules/process/never-push.md),
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Never end a turn idle with work queued

The ruling below, Main's, has no rule file yet, so this section is a copy,
the one exception to the links above, until row F1282 gives the ruling a
rule file and this section becomes a link to it.

Before a turn ends, one holds: a run is in flight (its completion notice
wakes me); I have said in one line what blocks me (a review, a quota, russ,
another foreman); or the queue is empty (Main's ruling, row F1282).

## Design notes

- [foreman session design](/docs/plan/notes/foreman-session-design-2026-11-01.md)
- [foreman inbox model](/formal/README-foreman-inbox.md),
  [tools/agents/README.md](/tools/agents/README.md)

## Live state

Read [efforts, "Live state"](/docs/plan/efforts/README.md#live-state).
