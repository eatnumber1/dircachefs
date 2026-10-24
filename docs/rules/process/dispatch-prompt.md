---
id: rule-dispatch-prompt
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: dispatch-prompt
order: 10
layout: block
title: Dispatch prompt
index: process
index_order: 60
index_text: Dispatch, report, review and merge procedure.
---

2. **Dispatch.** The subagent's prompt contains: the worktree path and
   branch; the commit-subject prefix (the plan step, `N.M:`; never a
   review-finding label: eight `N4:` commits reached main on 2026-10-08
   and the CI subject gate rightly failed the push); the step's text
   from its phase file; `/AGENTS.md`; the files it
   should read first; the step's "done" criteria; and the instructions
   below. The prompt ends with a decomposition section: a short list of the
   chunks (greps, boilerplate, warning fixes, surveys) the dispatcher expects
   to go down a tier through foreman, each with its paths, and the delegation
   lane to use, or "none: do not delegate". The agent's step report answers
   with its `Delegated:` line. Agents are told not to explore the tree beyond
   that, not to touch files outside the step, to stop and report after two
   failed attempts at the same build or test error, and to leave the lane's
   Bazel server running (it is reused by the next step). After dispatching,
   refresh the dashboard's lanes and steps (step 6 says how; a Haiku subagent
   does it), and do the same when a lane's agent finishes or is stopped, or a
   Gemini job ends.
