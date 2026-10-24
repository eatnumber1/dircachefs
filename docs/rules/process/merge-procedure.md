---
id: rule-merge-procedure
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: merge-procedure
order: 10
layout: block
title: Merge procedure
index: process
index_order: 90
index_with: dispatch-prompt
---

6. **Merge.** In the lane: rebase the step branch on `origin/main` and
   rerun the tests. Run `.github/ci/commit_subjects.sh origin/main..<branch>`
   in the lane (the CI subject gate; two pushed runs were lost to a
   `N4:` and a `12.5 review:` subject before this line existed). Run the
   russ-gated files check over the branch
   ([4c](/docs/rules/process/russ-gated-files.md)); a refusal blocks the merge
   until russ has answered. Then, in
   `~/Sources/dircachefs`: `git fetch
   ~/Sources/dircachefs/lanes/lane-K step-N.M` and `git merge --ff-only
   FETCH_HEAD`; or `merge_lane` (`tools/agents/README.md`), which also runs
   the subject gate and `tools/repo_shape.py`, clears the lane's dashboard
   state and refuses a branch that is not a fast-forward. Update the status
   table and `log.md` and commit them. A foreman's merge commit names
   the follow-up rows it satisfies, and the foreman closes them in
   `docs/plan/followups.tsv` in the same change, so a `closed:ID` trigger
   fires and no row stays open after its step landed.
   Then a Haiku subagent refreshes russ's private dashboard, "dcfs Mission
   Control" (https://claude.ai/artifact/EVypNNcogbNcxzRjBYp8rK). The
   uploads (asset publish, `ArtifactData` update with `if_version`, then
   `mark-uploaded`) are the subagent's, not the orchestrator's (russ,
   2026-10-18: "Use subagents!", sent while the orchestrator was
   hand-uploading dashboard datasets; the update's `data` holds `source` and
   `updated` at the top level; the subagent follows the
   `dcfs-dashboard-upload` skill). The refresh rewrites its four
   snapshot files (the steps in flight and queued, in the Queue's order;
   each lane's step, agent type, model and effort, which the
   `dashboard_lanes` hooks write to `~/.cache/dcfs-dashboard/lanes.json`
   on every agent launch and finish (`tools/agents/README.md`; after an
   upload, `mark-uploaded`, or the PostToolUse reminder; the Stop hook
   is silent about it); the
   quota readings
   from "Quota management" below; `gh run list --limit 12`; and
   `~/.cache/dcfs-dashboard/plan.json`, every plan step, its phase, title,
   state and evidence. `dashboard_lanes.py` regenerates plan.json from
   `phases/*.md`, the README's phase table and `log.md` when main moves
   (`tools/agents/README.md`, `plan`), so nobody maintains it by hand.
   Upload each as an asset and point its dataset at the new file with a
   fresh `updated` time, all datasets in one batch write. At most one
   refresh per turn, at its end, covering every change in it; old
   uploads are not deleted one by one (each refresh's calls re-read the
   orchestrator's whole context; russ agreed 2026-10-16). Its datasets go stale after a day or two and
   say so on the page, which is the reminder when a refresh is missed.
   Before any refresh, list what each lane's checkout is on (`git -C
   <lane> branch --show-current`) against the running agents, so the
   lanes table reflects the lanes, not memory.
   The lane stays for the next step.
