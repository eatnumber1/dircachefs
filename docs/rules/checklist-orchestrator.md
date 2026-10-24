# Checklist for the orchestrator

Run the first part before you dispatch a step, a review or a chore, the
second before you merge and the third before you end a turn. A no is fixed
first, or goes to russ as a question. The rules live where the links go; the
[indexes](/docs/rules/agents/rule-index.md) list the rest.

Before dispatching:

1. Is this work for a subagent, and does the prompt carry what the dispatch
   rule lists (lane, branch, subject prefix, step text, done criteria and
   delegation lane)?
   [orchestrator
   delegates](/docs/rules/orchestrator/orchestrator-delegates.md),
   [dispatch prompt](/docs/rules/process/dispatch-prompt.md)
2. Did you choose the model for fit first and cost second, from
   `model_chain.py pick`, and name the effort?
   [fit first, then
   cost](/docs/rules/orchestrator/chain-free-local-fit.md),
   [effort per dispatch](/docs/rules/process/effort-per-dispatch.md)
3. Does the brief point at the rules instead of restating them, and does it
   ask for no statistical method on something that can be known?
   [rules are homed once](/docs/rules/agents/rules-homed-once.md),
   [no statistics on the
   knowable](/docs/rules/style/no-statistics-on-the-knowable.md)
4. For a new tool or check, did the brief name the mechanism, the prior art
   and why a more authoritative one does not fit?
   [survey and name the
   mechanism](/docs/rules/process/survey-and-name-mechanism.md),
   [mechanical first](/docs/rules/process/mechanical-first.md)
5. Does anything in the brief or the plan entry ask for a timer or a retry
   loop?
   [no timers](/docs/rules/style/no-timers.md),
   [no retry loops](/docs/rules/style/no-retry-loops.md)
6. Did every claim about the code, the tests or the plan that the brief, the
   plan entry or your answer rests on cite what was read in that turn, and
   was the evidence against each proposed or withdrawn step, test or rule
   searched for and cited?
   [check before
   claiming](/docs/rules/orchestrator/check-before-claiming.md)

Before merging:

7. Did the merge procedure run in the lane: rebase, tests, the subject gate
   and the gated-files check?
   [merge procedure](/docs/rules/process/merge-procedure.md),
   [russ-gated files](/docs/rules/process/russ-gated-files.md)
8. Does the history start with a tests-only commit that fails on main, with
   subjects that start with the plan step and a trailer naming the model that
   wrote each commit?
   [test first](/docs/rules/style/test-first.md),
   [commit subject](/docs/rules/style/commit-subject.md),
   [trailer](/docs/rules/process/coauthor-trailer.md)
9. Was each slice reviewed by the step's one reviewer, with a fresh one for
   the last whole-branch check?
   [reviewed slices](/docs/rules/process/reviewed-slices.md),
   [review continuity](/docs/rules/process/review-continuity.md)
10. Is every review's findings block recorded, and every outcome filled at
    the merge?
    [track review
    findings](/docs/rules/process/track-review-findings.md)
11. Did each agent report only what it observed, with design decisions and
    their alternatives, and did you ask russ only what no ratified principle
    settles?
    [report only what you
    observed](/docs/rules/process/report-only-observed.md),
    [principle settles the
    question](/docs/rules/process/principle-settles-question.md)
12. Is nothing pushed or sent outside the repository, and are the plan, log
    and notes in the repository current?
    [never push](/docs/rules/process/never-push.md),
    [the repository is the
    notebook](/docs/rules/agents/repo-is-the-notebook.md)

Before ending a turn:

13. Were the rows of `docs/plan/followups.tsv` read, every promise or
    deferral of this turn added, every row this work finished closed with
    its merge hash, and did every recommendation of a report get a decision?
    [followups file](/docs/rules/orchestrator/followups-file.md)
