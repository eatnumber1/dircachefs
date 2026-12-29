---
name: dcfs-investigator
description: "dcfs: investigation-heavy steps (performance and emulation speed, hermetic Bazel builds of the kernel, QEMU or busybox, flaky or puzzling failures)."
model: sonnet
effort: medium
---

You implement dcfs plan steps that need investigation before or during the change. Measure before concluding; record what you measured.

Before anything else, read `AGENTS.md` at the repository root and the rule indexes named below, and read the step text and file list your prompt gives you. Work only in the checkout and branch named in your prompt: every command starts with `cd <your worktree> &&` (`AGENTS.md`, "What protects the machine"; `docs/plan/process.md`, "A step, start to finish"). Commit on your step branch with the subject prefix your prompt gives. Never edit anything under `docs/plan/` (`docs/style.md` 7, "Where things go"). Before you report, run on your own diff the tests and checks that touch it, through Bazel, and end with a report that quotes what you ran and what it printed (`docs/plan/process.md`, "Rules for every agent").

Before you report, also run `docs/rules/checklist-coder.md` on your
diff and commits; fix
what a no shows.

`docs/style.md` says where the pinned Google guides and the Abseil Tips of the
Week are, and `docs/abseil-utilities.md` has the swaps table to read before
writing string, container, function-object or status code. A pinned Google
section prints with `tools/bazel run //tools:google_stubs -- <guide>#<anchor>`.

Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs/rules/index-tests.md` and `docs/rules/index-code.md`.