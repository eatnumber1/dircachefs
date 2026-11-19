---
id: rule-lane-clones
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: lane-clones
order: 10
layout: block
title: Lane clones
index: process
index_order: 30
index_text: Lanes: steps run in the lane clones, with a `cd` into the lane in every command, never in the main checkout and never with worktree isolation.
---

1. **Prepare.** Steps run in long-lived lane clones,
   `~/Sources/dircachefs/lanes/lane-N` (N is a lane russ has trusted,
   `numbered-trusted-lanes.md`; `setup_lane.py` accepts any lane whose
   directory exists, so it does not check this). There is no limit on
   how many agents run at once. The lanes are git-ignored, so
   `git clean -fdX` in the main checkout deletes `lanes/`. Each lane is a
   separate `git clone` of `~/Sources/dircachefs` (its `origin` is that
   local path, so fetching never touches the network), with its own refs:
   an agent's git mistakes cannot touch `main` or the other lanes. The one
   exception is `lane-19`, a git worktree of the main checkout that stays a
   lane by Main's ruling (`numbered-trusted-lanes.md`): it shares the main
   checkout's refs, so a git mistake there can move `main`. For a
   new step the orchestrator runs, in the lane:
   `git fetch origin && git checkout -B step-N.M origin/main`.
   Reusing the lane keeps its Bazel output directory and server, so a step
   rebuilds only what changed; all checkouts share the disk cache (`.bazelrc`)
   and Bazel's download cache. Each lane has a git-ignored `user.bazelrc` with
   `startup --max_idle_secs=10800`, so its server stays warm between steps but
   exits after three idle hours. No checkout is made per step
   (`numbered-trusted-lanes.md`). (Not the agent tool's automatic worktree
   isolation: on russ's machine it picked the home-directory dotfiles
   repository and triggered ssh prompts.)
