---
id: rule-lane-clones
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
purpose: An agent's git mistakes cannot touch main or another lane, and a reused lane rebuilds only what changed.
who: [everyone]
applies_when: You set up a lane for a new piece of work.
section: lane-clones
order: 10
layout: block
title: Lane clones
index: process
index_order: 30
index_text: Lanes: steps run in the lane clones, with a `cd` into the lane in every command, never in the main checkout and never with worktree isolation.
---

An agent must not work in the main checkout.

<!-- background -->

1. **Prepare.** Steps run in long-lived lane clones,
   `~/Sources/dircachefs/lanes/lane-N` (N is a lane russ has trusted,
   `numbered-trusted-lanes.md`). There is no limit on
   how many agents run at once. The lanes are git-ignored, so
   `git clean -fdX` in the main checkout deletes `lanes/`. Each lane is a
   separate `git clone` of `~/Sources/dircachefs` (its `origin` is that
   local path, so fetching never touches the network), with its own refs:
   an agent's git mistakes cannot touch `main` or the other lanes, except
   the one ruled exception in `numbered-trusted-lanes.md`. For a new step
   the orchestrator runs, in the lane:
   `git fetch origin && git checkout -B step-N.M origin/main`.
   Reusing the lane keeps its Bazel output directory and server, so a step
   rebuilds only what changed; all checkouts share the disk cache (`.bazelrc`)
   and Bazel's download cache. How long an idle server stays is `.bazelrc`'s,
   the same in every lane; no lane's `user.bazelrc` says otherwise. No checkout
   is made per step (`numbered-trusted-lanes.md`). (Not the agent tool's automatic worktree
   isolation: on russ's machine it picked the home-directory dotfiles
   repository and triggered ssh prompts.)
