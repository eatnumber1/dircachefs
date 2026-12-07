# Checklist for the agent that wrote the change

Run this before you report, on your own diff, with the diff and the
commits in front of you. Answer each question yes or no; a no is fixed
before you report, or the report says why not. The rules live where the
links go; the [indexes](/docs/rules/agents/rule-index.md) list the rest.

1. Did a test that fails on the unchanged code come first, with the failure
   shown and no test weakened, do the tests run in QEMU guests, does each
   test fail for a plausible wrong implementation and assert the exact error
   the spec names, and does every new known-bug cell fail for its stated
   reason, with a model state for every crash window of the code step?
   [test first](/docs/rules/style/test-first.md),
   [tests in QEMU](/docs/rules/style/tests-in-qemu.md),
   [matchers over booleans](/docs/rules/style/matchers-over-booleans.md),
   [TLA conventions](/docs/rules/style/tla-conventions.md),
   [the protocol model](/docs/rules/design/design-protocol-model.md)
2. Did you read the docs of every tool, flag, API or library new to this
   repository before using it, and cite what you read where you use it?
   [read the docs](/docs/rules/agents/read-the-docs.md)
3. Does your code keep to the rule against statistical methods on what can
   be known?
   [no statistics on the
   knowable](/docs/rules/style/no-statistics-on-the-knowable.md)
4. Is there no timer, sleep or retry loop in what you added?
   [no timers](/docs/rules/style/no-timers.md),
   [no retry loops](/docs/rules/style/no-retry-loops.md)
5. Does each comment, README or doc you added say the non-obvious why, does
   code added for a reason name its source, do they claim only what the code,
   tests or model show, does a kernel or tool claim cite the pinned source
   you read, and does a doc or comment that states a guarantee cite the test
   or model property that shows it, as path:symbol?
   [comments name their source](/docs/rules/style/comments-name-source.md),
   [check before
   claiming](/docs/rules/orchestrator/check-before-claiming.md),
   [kernel citation form](/docs/rules/style/kernel-citation-form.md),
   [cite by symbol](/docs/rules/style/cite-by-symbol.md),
   [self-explanatory code
   first](/docs/rules/style/comments-self-explanatory.md)
6. Does every bound, limit or size constant say where its value comes from,
   and after any change of one, was the old value grepped out of the docs,
   every number in a doc derived from code or BUILD data generated or
   recomputed and checked, and every cited symbol found again after the final
   rebase?
   [numbers cite their
   source](/docs/rules/style/numbers-cite-their-source.md),
   [cite by symbol](/docs/rules/style/cite-by-symbol.md),
   [check before
   claiming](/docs/rules/orchestrator/check-before-claiming.md)
7. Did you ask what the backing does for each operation you touched, and can
   you name the input that reaches each branch you added and the test that
   fails if it flips, and did you delete the code, rows and agent-read text
   that nothing uses any more?
   [behave like the backing](/docs/rules/design/behave-like-backing.md),
   [reachable cause](/docs/rules/style/reachable-cause.md)
8. Does the change copy a limit another component owns, add a branch where
   an existing path would do, or depend on a scratch script that is not
   checked in?
   [reuse existing paths](/docs/rules/design/reuse-existing-paths.md),
   [scratch becomes a tool](/docs/rules/style/scratch-becomes-a-tool.md)
9. Did you read `docs/abseil-utilities.md` before writing code it covers?
   [reach for Abseil](/docs/rules/style/reach-for-abseil.md)
10. Is the new code covered, error paths included, by a test that runs where
    coverage collects it (a guest, not host-only), and the coverage baseline
    untouched or higher?
    [never lower coverage](/docs/rules/style/never-lower-coverage.md),
    [coverage baseline](/docs/rules/process/coverage-baseline.md)
11. Did `bazel test --config=fast //tools/...` pass on your diff, with
    warnings as errors, and does
    `python3 -I tools/agents/dashboard_lanes.py f-number rows .` exit 0 in
    your lane?
    [run the style
    checks](/docs/rules/process/agent-runs-style-checks.md),
    [warnings are errors](/docs/rules/style/warnings-are-errors.md),
    [followups numbers](/docs/rules/orchestrator/followups-file.md)
12. Does each commit subject start with the plan step, and does each body say
    why, show the failing-first run and carry the trailer naming the model
    that wrote it?
    [commit subject](/docs/rules/style/commit-subject.md),
    [commit body](/docs/rules/style/commit-body.md),
    [trailer](/docs/rules/process/coauthor-trailer.md)
13. Does your report say only what you observed, with the red run's output
    and any required mutation or coverage numbers saved where it quotes them,
    give each design decision with its real alternative, show that it traced
    each restriction it proposes to change, and carry the `Delegated:` line?
    [report only what you
    observed](/docs/rules/process/report-only-observed.md),
    [Chesterton's fence](/docs/rules/process/chesterton-fence.md),
    [agent report](/docs/rules/process/agent-report.md),
    [design decisions](/docs/rules/process/report-design-decisions.md),
    [delegate down](/docs/rules/process/delegate-down.md)
