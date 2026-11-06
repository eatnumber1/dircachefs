---
id: rule-everything-through-bazel
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 20
layout: bullet
title: Everything goes through Bazel
index: style
index_order: 550
index_with: bazel-style
---

**Everything goes through Bazel.** Every build step, tool, image and
test is a Bazel target with declared inputs; nothing is built or run by
a script outside the graph, and a check keeps no fallback for running
outside Bazel (russ, 2026-10-25, on a fallback kept for running the
repository shape check directly: "Why do we need a fallback? Shouldn't
these tests always run through bazel?"; F568 gives it a Bazel route that
sees untracked files and removes the direct one). That is what makes
Bazel's caching of builds and test results sound, locally and in CI (the
restored disk cache lets unchanged tests count as passed, and there is
no periodic forced rerun: flake hunting is a targeted `--runs_per_test`
on the changed tests). Lanes run Bazel with `--config=agent` from their
user.bazelrc, so agents see only warnings, errors and failing tests,
plus the exit status.
Shut down Bazel servers you started in temporary worktrees when you are
done with them.
