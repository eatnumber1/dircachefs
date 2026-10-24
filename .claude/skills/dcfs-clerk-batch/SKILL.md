---
name: dcfs-clerk-batch
description: >-
  Run a dcfs bookkeeping clerk batch. Use when the Stop hook or PostToolUse
  hook reports clerk-queue items, or when you are dispatched as the clerk
  (dcfs-mechanical) with a drained batch.
---

# Clerk batch

The orchestrator queues small plan and doc edits; the clerk applies them in
one batch ([`rule-clerk-batches`](/docs/plan/process.md#rule-clerk-batches),
[`rule-orchestrator-context`](/docs/plan/process.md#rule-orchestrator-context)).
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
   ([`rule-edit-tool-not-scripts`](/docs/plan/process.md#rule-edit-tool-not-scripts)).
   A file the brief lists as being edited on a branch is off-limits: skip
   its item and report it.
2. A rule you change or add keeps its anchor
   `<a id="rule-NAME"></a>` and has exactly one line in one topic index
   ([`rule-rule-index`](/AGENTS.md#rule-rule-index)).
3. Append one entry for the batch to the bottom of `docs/plan/log.md`,
   `- YYYY-MM-DD, clerk batch N: what changed`, with N one more than the
   last batch in the log. A merge also updates the status table
   ([`rule-merge-procedure`](/docs/plan/process.md#rule-merge-procedure)).
4. Stage any ledger rows the tools left uncommitted
   (`docs/plan/dispatch-ledger.tsv`, `docs/plan/review-findings.tsv`) in the
   same commit.
5. Run `python3 -I tools/repo_shape.py`; it fails on a rule with no index
   entry, an index entry whose marker is gone, and a dead link in a skill.
6. Commit on `main`: subject `plan: clerk batch: <short summary>` within
   72 columns ([`rule-commit-subject`](/docs/rules/style/commit-subject.md)),
   body ending with the Co-Authored-By trailer naming your model
   ([`rule-commit-body`](/docs/rules/style/commit-body.md)). Run
   `bash .github/ci/commit_subjects.sh origin/main..main`.
7. Report the commit hash, the subject gate's result, and every item you
   skipped and why. Never push
   ([`rule-never-push`](/docs/plan/process.md#rule-never-push)).
