---
id: rule-everything-through-bazel
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
purpose: Declared inputs are what make Bazel's caching of builds and test results sound.
who: [everyone]
applies_when: You build, test, generate or run anything in the repository.
waits_for: [F568]
section: 3
order: 20
layout: bullet
title: Everything goes through Bazel
index: style
index_order: 550
index_with: bazel-style
---

Each build step, tool, image and test must be a Bazel target. Each Bazel
command must run through `tools/bazel`. A check must not contain a fallback
outside Bazel. The untracked-file check may contain a fallback outside Bazel.

<!-- background -->

**Everything goes through Bazel.** Every build step, tool, image and
test is a Bazel target with declared inputs; nothing is built or run by
a script outside the graph, and a check keeps no fallback for running
outside Bazel (russ, 2026-10-25, on a fallback kept for running the
repository shape check directly: "Why do we need a fallback? Shouldn't
these tests always run through bazel?"). That is what makes Bazel's
caching of builds and test results sound, locally and in CI (the
restored disk cache lets unchanged tests count as passed, and there is
no periodic forced rerun: flake hunting is a targeted `--runs_per_test` on the
changed tests). One direct route remains until F568 replaces it:
`python3 -I tools/repo_shape.py`, run from the checkout, is the only check that
sees untracked files (`docs/testing.md`); F568 gives that check a Bazel route
and removes the direct one. Lanes run Bazel with `--config=agent` from their
user.bazelrc, so agents see only warnings, errors and failing tests, plus the
exit status.
`tools/bazel` gets the pinned launcher itself and checks its hash, so that a
machine needs nothing installed (russ, 2026-12-27: "Can we have agents run
tools/bazel instead? I want the repo entirely self-contained"). A person who has
Bazelisk may run `bazel`, which starts the same script.
Shut down Bazel servers you started in temporary worktrees when you are
done with them.
