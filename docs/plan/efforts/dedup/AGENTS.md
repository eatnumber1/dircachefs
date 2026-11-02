# Effort: dedup (foreman: Milner, was foreman-12)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Scope

Code deduplication and embedding models (russ, 2026-11-01: "Yes I still want
it", of the 25.27 embedding line). Rows F23 (the six embedding steps become
plan entries), F57 (embeddings against the AST and IR engines) and F132
(IR-specific embedding models). Reports to Main. The foreman's running log is
a local handoff file, not in the repository.

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- Routing: [route before dispatch](/docs/rules/process/route-before-dispatch.md),
  [model choice](/docs/rules/process/model-choice.md),
  [live quota](/docs/rules/process/live-quota-readings.md),
  [pace Claude quota](/docs/rules/process/pace-claude-quota.md). Every worker,
  survey and review goes through `model_chain.py pick`: free, then Yubaba,
  then agy, then Max. Embedding runs are CPU work through the Bazel gate and
  spend no model quota.
- Bazel: [everything through Bazel](/docs/rules/style/everything-through-bazel.md),
  [Bazel with KVM](/docs/rules/process/bazel-kvm.md).
- [Escalate to Main](/docs/rules/process/escalate-to-main.md): message Main
  only to escalate, decide or deliver what it asked for; progress goes in
  the rows and the handoff.
- [Never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Where the work stands

- Plan note: `docs/plan/notes/dedup-plan-2026-11-02.md`.
- Plan entries: `docs/plan/phases/25-style-convergence.md`, 25.27, 25.27a,
  25.27a-IR.
- Evidence so far: `docs/plan/notes/embeddings-benchmark-2026-10-24/`,
  `docs/plan/notes/embeddings-survey-2026-10-24.md`,
  `docs/plan/notes/clone-detection-prior-art-2026-10-24.md`,
  `tools/embeddings/`.
- russ's words on the embedding line:
  `docs/plan/notes/opencode-pending-2026-10-21.md`, the 25.27 entries.
