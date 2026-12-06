---
name: dcfs-clerk-batch
description: >-
  Run a dcfs bookkeeping clerk batch. Use when the Stop hook or PostToolUse
  hook reports clerk-queue items, or when you are dispatched as the clerk
  (dcfs-mechanical) with a drained batch.
---

# Clerk batch

The orchestrator queues small plan and doc edits; the clerk applies them in
one batch ([`rule-clerk-batches`](/docs/rules/process/clerk-batches.md),
[`rule-orchestrator-context`](/docs/rules/process/orchestrator-context.md)).
The clerk is `dcfs-mechanical` at effort low
(`.claude/agents/dcfs-mechanical.md`).

**Orchestrator: dispatch.**
1. Empty the queue and print the brief, then send it to one clerk. Empty
   output means nothing is queued.
   ```bash
   cd ~/Sources/dircachefs
   python3 -I tools/agents/dashboard_lanes.py clerk-queue drain
   ```
2. Before dispatching, list in the brief every file a running branch is
   editing; the clerk leaves those alone.

**Clerk: apply.**
1. Work in the main checkout, `~/Sources/dircachefs`, on `main`. Edit
   exactly the files each item names, with the Edit tool
   ([`rule-edit-tool-not-scripts`](/docs/rules/process/edit-tool-not-scripts.md)).
   A file the brief lists as being edited on a branch is off-limits: skip
   its item and report it.
2. A rule you change or add is one file, `docs/rules/<topic>/NAME.md`, with
   the front matter of its topic index line; run
   `python3 -I tools/rules_gen.py --write` after it (no Bazel)
   ([`rule-rule-index`](/docs/rules/agents/rule-index.md)).
3. Append one entry for the batch to the bottom of `docs/plan/log.md`,
   `- YYYY-MM-DD, clerk batch N: what changed`, with N one more than the
   last batch in the log. A merge also updates the status table
   ([`rule-merge-procedure`](/docs/rules/process/merge-procedure.md)).
4. No tool leaves a row in the main checkout: the dispatch ledger is in the
   dashboard directory and review findings are committed on the step's
   branch. A change under `docs/plan/review-findings/` in `git status` is a
   stray; report it, do not commit it.
5. Run `bazel test //tools:repo_shape_test`; it fails on a rule with no index
   entry, an index entry whose marker is gone, and a dead link in a skill.
6. Commit on your clerk branch (not `main`) and merge it through `merge_lane`.
   Subject `plan: clerk batch: <short summary>` within 72 columns
   ([`rule-commit-subject`](/docs/rules/style/commit-subject.md)),
   a body as the commit-body rule says (its final trailer block includes
   the Co-Authored-By trailer naming your model)
   ([`rule-commit-body`](/docs/rules/style/commit-body.md)). Run
   `bash .github/ci/commit_subjects.sh origin/main..main`.
7. Report the commit hash, the subject gate's result, and every item you
   skipped and why. Never push
   ([`rule-never-push`](/docs/rules/process/never-push.md)).
