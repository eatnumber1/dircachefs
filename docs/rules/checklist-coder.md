# Checklist for the agent that wrote the change

Run this before you report, on your own diff, with the diff and the
commits in front of you. Answer each question yes or no; a no is fixed
before you report, or the report says why not. The rules live where the
links go; the [indexes](/docs/rules/agents/rule-index.md) list the rest.

1. Did a test that fails on the unchanged code come first, with the failure
   shown, no test weakened, and each test run in a QEMU guest unless it needs
   neither root nor the kernel?
   [test first](/docs/rules/style/test-first.md),
   [tests in QEMU](/docs/rules/style/tests-in-qemu.md)
2. Did you read the docs of every tool, flag, API or library new to this
   repository before using it, and cite what you read where you use it?
   [read the docs](/docs/rules/agents/read-the-docs.md)
3. Is every fact the code assumes fixed pinned by a test that fails when it
   stops holding, is every fact that varies read at the moment of use, and is
   a statistical method used only on what has no documentation and no source?
   [no statistics on the
   knowable](/docs/rules/style/no-statistics-on-the-knowable.md)
4. Is there no timer, sleep or retry loop in what you added?
   [no timers](/docs/rules/style/no-timers.md),
   [no retry loops](/docs/rules/style/no-retry-loops.md)
5. Does each comment you added say the non-obvious why, and does code added
   for a reason name its source?
   [comments name their source](/docs/rules/style/comments-name-source.md),
   [self-explanatory code
   first](/docs/rules/style/comments-self-explanatory.md)
6. Does every bound, limit or size constant say where its value comes from?
   [numbers cite their
   source](/docs/rules/style/numbers-cite-their-source.md)
7. For each operation you touched, did you ask what the backing does, and for
   each branch you added, can you name the input that reaches it?
   [behave like the backing](/docs/rules/design/behave-like-backing.md),
   [reachable cause](/docs/rules/style/reachable-cause.md)
8. Did you read `docs/abseil-utilities.md` before writing string, container,
   function-object or status code?
   [reach for Abseil](/docs/rules/style/reach-for-abseil.md)
9. Is the new code covered, error paths included, and the coverage baseline
   untouched or higher?
   [never lower coverage](/docs/rules/style/never-lower-coverage.md)
10. Did `bazel test --config=fast //tools/...` pass on your diff, with
    warnings as errors?
    [run the style
    checks](/docs/rules/process/agent-runs-style-checks.md),
    [warnings are errors](/docs/rules/style/warnings-are-errors.md)
11. Does each commit subject start with the plan step, and does each body say
    why, show the failing-first run and end with the trailer naming the model
    that wrote it?
    [commit subject](/docs/rules/style/commit-subject.md),
    [commit body](/docs/rules/style/commit-body.md),
    [trailer](/docs/rules/process/coauthor-trailer.md)
12. Does your report say only what you observed, give each design decision
    with its real alternative, and carry the `Delegated:` line?
    [report only what you
    observed](/docs/rules/process/report-only-observed.md),
    [design decisions](/docs/rules/process/report-design-decisions.md),
    [delegate down](/docs/rules/process/delegate-down.md)
