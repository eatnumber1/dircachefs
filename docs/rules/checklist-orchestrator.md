# Checklist for the orchestrator

Run the first part before you dispatch a step, a review or a chore, the
second before you merge and the third before you end a turn. A no is fixed
first, or goes to russ as a question. The rules live where the links go; the
[indexes](/docs/rules/agents/rule-index.md) list the rest.

Before dispatching:

1. Is this work for a subagent, and does the prompt carry everything the
   dispatch rule lists?
   [orchestrator
   delegates](/docs/rules/orchestrator/orchestrator-delegates.md),
   [dispatch prompt](/docs/rules/process/dispatch-prompt.md)
2. Did you choose the model for fit first and cost second, from
   `model_chain.py pick`, and name the effort?
   [fit first, then
   cost](/docs/rules/orchestrator/chain-free-local-fit.md),
   [effort per dispatch](/docs/rules/process/effort-per-dispatch.md)
3. Does the brief point at the rules instead of restating them, and is it
   free of a statistical method on something that can be known, a timer or
   a retry loop?
   [rules are homed once](/docs/rules/agents/rules-homed-once.md),
   [no statistics on the
   knowable](/docs/rules/style/no-statistics-on-the-knowable.md),
   [no timers](/docs/rules/style/no-timers.md),
   [no retry loops](/docs/rules/style/no-retry-loops.md)
4. Did the brief for a new tool or check name the mechanism, the prior art
   and why a more authoritative one does not fit?
   [survey and name the
   mechanism](/docs/rules/process/survey-and-name-mechanism.md),
   [mechanical first](/docs/rules/process/mechanical-first.md)
5. Did every claim about the code, the tests or the plan that the brief, the
   plan entry or your answer rests on cite what was read in that turn, and
   was the evidence against each proposed or withdrawn step, test or rule
   searched for and cited?
   [check before
   claiming](/docs/rules/orchestrator/check-before-claiming.md)

Before merging:

6. Did the merge go through `tools/agents/merge_lane.py` -- rebase, the
   affected tests, the subject gate and the gated-files check -- with no
   tests run by hand and no conflict resolved by the orchestrator, a
   conflict going back to a foreman run?
   [merge procedure](/docs/rules/process/merge-procedure.md),
   [merge through
   merge_lane](/docs/rules/process/merge-through-merge-lane.md),
   [russ-gated files](/docs/rules/process/russ-gated-files.md)
7. Is no code merge landing while a test it can affect is red on main,
   except the fix itself?
   [broken main blocks code
   merges](/docs/rules/process/broken-main-blocks-merges.md)
8. Does the history start with a tests-only commit that fails on main, with
   subjects that start with the plan step and a trailer naming the model
   that wrote each commit?
   [test first](/docs/rules/style/test-first.md),
   [commit subject](/docs/rules/style/commit-subject.md),
   [trailer](/docs/rules/process/coauthor-trailer.md)
9. Was each slice reviewed by the step's one reviewer, with a fresh one for
   the last whole-branch check, and is every review's findings block
   recorded with every outcome filled at the merge?
   [reviewed slices](/docs/rules/process/reviewed-slices.md),
   [review continuity](/docs/rules/process/review-continuity.md),
   [track review
   findings](/docs/rules/process/track-review-findings.md)
10. Did each agent report only what it observed, with design decisions and
    their alternatives, and did you ask russ only what no ratified principle
    settles?
    [report only what you
    observed](/docs/rules/process/report-only-observed.md),
    [principle settles the
    question](/docs/rules/process/principle-settles-question.md)
11. Is nothing pushed or sent outside the repository, and are the plan, log
    and notes in the repository current?
    [never push](/docs/rules/process/never-push.md),
    [the repository is the
    notebook](/docs/rules/agents/repo-is-the-notebook.md)

Before ending a turn:

12. Were the rows of `docs/plan/followups.tsv` read, every promise or
    deferral of this turn added, every row this work finished closed with
    its merge hash, and did every recommendation of a report get a decision?
    [followups file](/docs/rules/orchestrator/followups-file.md)
13. Do the tools that change the repository or main live in `tools/` and get
    reviewed, with scratch scripts read-only, and does the handoff cite only
    repository tools and rule files, with `docs/plan/orchestrator.md`
    re-read and this checklist run after every compaction?
    [repository tools](/docs/rules/process/repository-tools.md),
    [handoffs cite repository
    tools](/docs/rules/process/handoff-cites-repo-tools.md)
