# Checklist for the orchestrator

Run the matching moment before acting, including when messaging a foreman.
Answer each question yes or no; fix a no first or report why not. The
[indexes](/docs/rules/agents/rule-index.md) list the rest. Follow-up links
identify subjects still awaiting a rule file, not additional ratified rules.

## before-dispatch

1. Is the lane free of live runs and another foreman's claim?
   [lane claims](/docs/rules/process/lane-claims.md),
   [lane ownership, F87](/docs/plan/followups/F87.tsv)
2. Is the lane's working tree clean?
   [dirty lanes, F111](/docs/plan/followups/F111.tsv)
3. Does the chosen model fit the job?
   [fit before cost](/docs/rules/orchestrator/chain-free-local-fit.md),
   [effort](/docs/rules/process/effort-per-dispatch.md),
   [model choice](/docs/rules/process/model-choice.md)
4. Do quota and concurrency permit this dispatch?
   [live quota](/docs/rules/process/live-quota-readings.md),
   [non-perishable credits](/docs/rules/process/non-perishable-credits.md),
   [spend perishable quota](/docs/rules/process/spend-perishable-quota.md),
   [concurrency](/docs/rules/process/parallelism-and-budget.md)
5. Does the brief carry the worker's lane and completion instructions?
   [dispatch](/docs/rules/process/dispatch-prompt.md),
   [lane](/docs/rules/process/stay-in-lane.md),
   [foreground](/docs/rules/process/foreground-commands.md),
   [local instructions and completion, F161](/docs/plan/followups/F161.tsv)
6. Is the step next in the approved order?
   [order of work](/docs/rules/process/order-of-work.md)
7. Does the brief link the applicable rules?
   [rules homed once](/docs/rules/agents/rules-homed-once.md),
   [knowable facts](/docs/rules/style/no-statistics-on-the-knowable.md),
   [no timers](/docs/rules/style/no-timers.md),
   [no retry loops](/docs/rules/style/no-retry-loops.md)
8. Is the mechanism justified against prior art?
   [survey](/docs/rules/process/survey-and-name-mechanism.md),
   [mechanical first](/docs/rules/process/mechanical-first.md)
9. Are the brief's claims supported by this turn's evidence?
   [check before claiming](/docs/rules/orchestrator/check-before-claiming.md)
10. Does each test in the brief name the production path it exercises, and the
    cheapest environment that shows its property: host-static, a guest, or host
    acceptance?
    [cheapest environment](/docs/rules/process/cheapest-environment.md),
    [design note path](/docs/rules/process/design-note-path.md)
11. Is the stateful or concurrent part of the change in the formal model in
    `formal/`, in this change or an earlier model step of it?
    [formal model everything](/docs/rules/process/formal-model-everything.md)

## before-merge

1. Is the deciding reviewer the chain's independent other-family reviewer?
   [chain](/docs/rules/orchestrator/chain-non-deciding.md),
   [independent review, F161](/docs/plan/followups/F161.tsv)
2. Did the foreman's history check pass?
   [test first](/docs/rules/style/test-first.md),
   [subjects](/docs/rules/style/commit-subject.md),
   [trailers](/docs/rules/process/coauthor-trailer.md)
3. Are the affected tests clear of main's red tests?
   [broken main, F135](/docs/rules/process/broken-main-blocks-merges.md)
4. Did the lane run the whole presubmit (`--config=presubmit //...`, no
   hand-picked targets) on the tree to merge, so that it has a pre-merge
   record?
   [pre-merge tier, F277](/docs/rules/process/broken-main-blocks-merges.md)
5. Is the merge using the repository merge tool?
   [merge_lane, F110/F139](/docs/rules/process/merge-through-merge-lane.md),
   [repository tools](/docs/rules/process/repository-tools.md),
   [gated files](/docs/rules/process/russ-gated-files.md)
6. Are the branch and merge hashes retained?
   [merge records](/docs/rules/process/merge-procedure.md)
7. Are the reviews and their findings complete?
   [slices](/docs/rules/process/reviewed-slices.md),
   [continuity](/docs/rules/process/review-continuity.md),
   [findings](/docs/rules/process/track-review-findings.md)
8. Is the report grounded in observations?
   [observations](/docs/rules/process/report-only-observed.md),
   [design alternatives](/docs/rules/process/report-design-decisions.md)

## run-ended

1. Did you read the summary and the worker's last words?
   [completion evidence, F161](/docs/plan/followups/F161.tsv)
2. Is the lane's dirty state accounted for?
   [dirty lanes, F111](/docs/plan/followups/F111.tsv)
3. Is the freed resource assigned its next ready work?
   [ready work, F154](/docs/rules/process/resource-ready-work.md)
4. Does each item of the brief appear in the worker's diff, with the worker's
   claims re-read at file:line after the final rebase?
   [step review](/docs/rules/process/step-review.md),
   [check before
   claiming](/docs/rules/orchestrator/check-before-claiming.md)

## before-stop

1. Did you list the stop candidates?
   [exact stops, F153](/docs/plan/followups/F153.tsv)
2. Are the target PIDs individually verified?
   [exact stops, F153](/docs/plan/followups/F153.tsv),
   [no self-matching kills](/docs/rules/agents/no-pkill-self.md)

## before-asking-russ

1. Is the question beyond ratified principles?
   [decide and report](/docs/rules/process/principle-settles-question.md),
   [default to the repository](/docs/rules/process/default-to-the-repo.md)
2. Is the answer unavailable from source?
   [check before claiming](/docs/rules/orchestrator/check-before-claiming.md)
3. Is every restriction the question asks to change traced first, or does
   it ask for none?
   [Chesterton's fence](/docs/rules/process/chesterton-fence.md)

## after-compaction

1. Did you re-read the orchestrator plan?
   [handoffs, F140](/docs/rules/process/handoff-cites-repo-tools.md)
2. Did you re-read the root local instruction files?
   [compaction context, F161](/docs/plan/followups/F161.tsv)
3. Does the handoff name only repository tools?
   [handoffs, F140](/docs/rules/process/handoff-cites-repo-tools.md)

## end-of-turn

1. Is every idle free resource clear of ready work?
   [ready work, F154](/docs/rules/process/resource-ready-work.md)
2. Does every live run have a wake or a watcher?
   [completion notices, F105](/docs/plan/followups/F105.tsv)
3. Is the follow-up ledger current?
   [follow-ups](/docs/rules/orchestrator/followups-file.md)
4. Is the repository notebook current and unpublished?
   [notebook](/docs/rules/agents/repo-is-the-notebook.md),
   [never push](/docs/rules/process/never-push.md)
5. Is every script that something durable depends on checked in as a tool?
   [scratch becomes a tool](/docs/rules/style/scratch-becomes-a-tool.md)

## three-hourly-pass

1. Did you read the observability foreman's turns and digest since the last
   pass?
   [escalate to Main](/docs/rules/process/escalate-to-main.md)
2. Did you look at the struggle outliers and ask why each rule they hit
   exists before applying it?
   [find and fix problems](/docs/rules/orchestrator/find-and-fix-problems.md)
3. Did you look for problems that should not exist?
   [find and fix problems](/docs/rules/orchestrator/find-and-fix-problems.md),
   [fix a repeated mistake now](/docs/rules/process/fix-repeated-mistakes-now.md)
4. Is every perishable pool spent by its reset, held back only by its
   ceiling, measured dependency holds and queued preferred work?
   [spend perishable quota](/docs/rules/process/spend-perishable-quota.md),
   [Claude quota](/docs/rules/process/pace-claude-quota.md)
5. Is any question to russ open for more than its limit?
   [needs russ list](/docs/rules/process/needs-russ-list.md)
6. Did you look for mechanisms that are special cases of one model, and does
   each unification's owner have it?
   [look for unifications](/docs/rules/orchestrator/look-for-unifications.md)
7. Did you re-evaluate where the work went against the goals and
   re-prioritize where it diverges?
   [re-prioritize](/docs/rules/orchestrator/re-prioritize.md)
