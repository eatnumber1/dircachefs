## Use c: rule paraphrases

| quantity | value |
|---|---|
| rules compared (docs/rules/, without the Google stubs) | 273 |
| rule units (titles, paragraphs, bullets) | 792 |
| known paraphrases: checklist questions with a rule link | 36 |
| known (question, rule) pairs | 66 |
| population units (.claude/**/*.md, CLAUDE.md) | 104 |
| population x rules pairs | 28392 |

### Known paraphrases caught, and the same threshold's flags

Each threshold is the score of the 90%-th (resp. last) best known pair.
'Flagged' counts population pairs at or above it whose unit does not link the
rule; the best 30 of them were read by hand.

| method | linked rule is top-1 | top-5 | top-10 | threshold (90%) | caught | flagged | best 30 read | threshold (100%) | caught | flagged | best 30 read |
|---|---|---|---|---|---|---|---|---|---|---|---|
| IDF n-gram overlap | 27/36 | 36/36 | 36/36 | 0.094 | 60/66 | 777 | 22 false, 8 restating, 0 unlabelled | 0.047 | 66/66 | 6801 | not read |
| granite-embedding-30m-english | 26/36 | 36/36 | 36/36 | 0.707 | 60/66 | 1100 | 24 false, 6 restating, 0 unlabelled | 0.599 | 66/66 | 13728 | not read |
| unixcoder-base | 27/36 | 35/36 | 35/36 | 0.329 | 60/66 | 7008 | 21 false, 9 restating, 0 unlabelled | 0.226 | 66/66 | 18272 | not read |
| bge-small-en-v1.5 | 26/36 | 34/36 | 36/36 | 0.675 | 60/66 | 3136 | 18 false, 12 restating, 0 unlabelled | 0.546 | 66/66 | 24041 | not read |

### IDF n-gram overlap, 90% threshold (0.094): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|
| 0.445 | 5. The report it ends with: diff summary, commands run with results, any deviation and design decision, then t (.claude/skills/dcfs-foreman/prompts.md) | process/agent-report | restates |
| 0.421 | End every report with the findings block `docs/plan/process.md` describes (rule "Track review findings so tren (.claude/agents/dcfs-style-reviewer.md) | process/track-review-findings | no |
| 0.421 | End every report with the findings block `docs/plan/process.md` describes (rule "Track review findings so tren (.claude/agents/dcfs-reviewer.md) | process/track-review-findings | no |
| 0.351 | When the orchestrator's prompt dispatches you as its bookkeeping clerk (`docs/plan/process.md`, "The orchestra (.claude/agents/dcfs-mechanical.md) | process/orchestrator-context | no |
| 0.341 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-protocol.md) | style/reach-for-abseil | restates |
| 0.341 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-mechanical.md) | style/reach-for-abseil | restates |
| 0.341 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-investigator.md) | style/reach-for-abseil | restates |
| 0.341 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-implementer.md) | style/reach-for-abseil | restates |
| 0.339 | **Reading the report.** Treat a finding as a lead until you have read the cited line. Send each fix back with  (.claude/skills/dcfs-review-briefs/SKILL.md) | process/review-continuity | no |
| 0.336 | 1. **Take the block.** Copy the review's findings block verbatim, one finding per line, seven fields, each pip (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.333 | Run the reviewer checklist in `docs/abseil-utilities.md` section 3 on every diff. (.claude/agents/dcfs-style-reviewer.md) | style/reach-for-abseil | no |
| 0.308 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.305 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | restates |
| 0.274 | Checklist for the prompt file: (.claude/skills/dcfs-foreman/prompts.md) | agents/end-of-work-checklists | no |
| 0.271 | 3. **Upload** each copy one at a time: Artifact tool, action `publish`, the url above, `asset: true`; pass no  (.claude/skills/dcfs-dashboard-upload/SKILL.md) | process/stop-on-denial | restates |
| 0.270 | 3. Tests first: which test fails first, which targets to run (`bazel test --config=fast //tools/...` and the s (.claude/skills/dcfs-foreman/prompts.md) | process/foreground-commands | no |
| 0.269 | **Every report ends with** (.claude/skills/dcfs-review-briefs/SKILL.md) | process/agent-report | no |
| 0.267 | Checklist for the prompt file: (.claude/skills/dcfs-foreman/prompts.md) | process/dispatch-prompt | no |
| 0.260 | Foreman has two modes. **Orchestrator mode** (today's default) runs a worker plus review/fix rounds and leaves (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.258 | 7. Report the commit hash, the subject gate's result, and every item you skipped and why. Never push (). (.claude/skills/dcfs-clerk-batch/SKILL.md) | style/commit-subject | no |
| 0.255 | Dashboard: https://claude.ai/artifact/EVypNNcogbNcxzRjBYp8rK. Sources: `~/.cache/dcfs-dashboard/NAME.json`. NA (.claude/skills/dcfs-dashboard-upload/SKILL.md) | process/merge-procedure | no |
| 0.250 | 1. Empty the queue and print the brief, then send it to one clerk. Empty output means nothing is queued. ```ba (.claude/skills/dcfs-clerk-batch/SKILL.md) | process/clerk-batches | no |
| 0.243 | 2. The lane, the branch (foreman made it) and the commit rules: subject prefix `N.M: `, trailer naming the mod (.claude/skills/dcfs-foreman/prompts.md) | style/no-retry-loops | restates |
| 0.243 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-protocol.md) | style/precedence-abseil-tips | no |
| 0.243 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-mechanical.md) | style/precedence-abseil-tips | no |
| 0.243 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-investigator.md) | style/precedence-abseil-tips | no |
| 0.243 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-implementer.md) | style/precedence-abseil-tips | no |
| 0.239 | 5. The report it ends with: diff summary, commands run with results, any deviation and design decision, then t (.claude/skills/dcfs-foreman/prompts.md) | process/report-design-decisions | no |
| 0.237 | 5. `review_findings.py summary` prints the counts by category, rule, severity and mechanizable; the patterns d (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.235 | **Questions for russ** are everything else that a reader with taste would pause on. Ask one whenever: (.claude/agents/dcfs-style-reviewer.md) | process/questions-and-rulings | no |

### IDF n-gram overlap, 100% threshold (0.047): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|

### granite-embedding-30m-english, 90% threshold (0.707): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|
| 0.897 | Run the reviewer checklist in `docs/abseil-utilities.md` section 3 on every diff. (.claude/agents/dcfs-style-reviewer.md) | style/reach-for-abseil | no |
| 0.879 | 1. Empty the queue and print the brief, then send it to one clerk. Empty output means nothing is queued. ```ba (.claude/skills/dcfs-clerk-batch/SKILL.md) | process/clerk-batches | no |
| 0.875 | 1. **Take the block.** Copy the review's findings block verbatim, one finding per line, seven fields, each pip (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.865 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.863 | Foreman has two modes. **Orchestrator mode** (today's default) runs a worker plus review/fix rounds and leaves (.claude/skills/dcfs-foreman/SKILL.md) | process/agy-invocation | no |
| 0.858 | 5. `review_findings.py summary` prints the counts by category, rule, severity and mechanizable; the patterns d (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.850 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | restates |
| 0.842 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-implementer.md) | agents/rules-homed-once | no |
| 0.841 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-investigator.md) | agents/rules-homed-once | no |
| 0.838 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-protocol.md) | agents/rules-homed-once | no |
| 0.835 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-protocol.md) | agents/rule-index | no |
| 0.834 | 3. Tests first: which test fails first, which targets to run (`bazel test --config=fast //tools/...` and the s (.claude/skills/dcfs-foreman/prompts.md) | style/everything-through-bazel | no |
| 0.834 | 3. Tests first: which test fails first, which targets to run (`bazel test --config=fast //tools/...` and the s (.claude/skills/dcfs-foreman/prompts.md) | process/no-bazel-run-fast | no |
| 0.833 | **History check.** In orchestrator mode foreman also runs `bash .github/ci/commit_subjects.sh BASE..HEAD` and  (.claude/skills/dcfs-foreman/SKILL.md) | process/reviewed-slices | no |
| 0.833 | 2. **Label it.** `--step` is the plan step with the slice letter when the review covered one slice (`25.47b`), (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/reviewed-slices | no |
| 0.830 | **Questions for russ** are everything else that a reader with taste would pause on. Ask one whenever: (.claude/agents/dcfs-style-reviewer.md) | process/questions-and-rulings | no |
| 0.830 | 2. **Label it.** `--step` is the plan step with the slice letter when the review covered one slice (`25.47b`), (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/step-review | no |
| 0.827 | You review style; you do not edit files, commit, run state-changing git commands, or run Bazel. (.claude/agents/dcfs-style-reviewer.md) | process/quiet-output | no |
| 0.826 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-implementer.md) | agents/rule-index | no |
| 0.826 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files), then `docs (.claude/agents/dcfs-investigator.md) | agents/rule-index | no |
| 0.823 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.823 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/agy-invocation | no |
| 0.819 | Rule indexes your role always reads: `docs/rules/authors-guide.md` (generated from the rule files) and `docs/r (.claude/agents/dcfs-mechanical.md) | agents/rules-homed-once | no |
| 0.819 | - the author left a one-line reason for departing from a preference and you cannot tell whether russ would acc (.claude/agents/dcfs-style-reviewer.md) | process/questions-and-rulings | no |
| 0.817 | The reviewer indexes are generated from the rule files' `audience:` tags (`bazel run //tools:rules_gen -- --wr (.claude/skills/dcfs-review-briefs/SKILL.md) | agents/rule-index | no |
| 0.817 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/dont-start-unfinishable | restates |
| 0.817 | You run on every step's diff before it merges (russ, 2026-10-16: the pre-commit review he asked for on 2026-10 (.claude/agents/dcfs-style-reviewer.md) | process/step-review | restates |
| 0.815 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-protocol.md) | process/delegate-down | restates |
| 0.815 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-mechanical.md) | process/delegate-down | restates |
| 0.815 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-investigator.md) | process/delegate-down | restates |

### granite-embedding-30m-english, 100% threshold (0.599): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|

### unixcoder-base, 90% threshold (0.329): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|
| 0.757 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.725 | Read your generated index `docs/rules/reviewer-style-review.md` (the rules no check enforces; `docs/style.md`  (.claude/agents/dcfs-style-reviewer.md) | agents/rule-index | no |
| 0.713 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-protocol.md) | style/reach-for-abseil | restates |
| 0.713 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-mechanical.md) | style/reach-for-abseil | restates |
| 0.713 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-investigator.md) | style/reach-for-abseil | restates |
| 0.713 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-implementer.md) | style/reach-for-abseil | restates |
| 0.713 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | restates |
| 0.699 | 3. Tests first: which test fails first, which targets to run (`bazel test --config=fast //tools/...` and the s (.claude/skills/dcfs-foreman/prompts.md) | process/no-bazel-run-fast | no |
| 0.695 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/dont-start-unfinishable | restates |
| 0.688 | 1. **Take the block.** Copy the review's findings block verbatim, one finding per line, seven fields, each pip (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.687 | Read `AGENTS.md` at the repository root, your generated indexes `docs/rules/reviewer-correctness.md` and `docs (.claude/agents/dcfs-reviewer.md) | style/structural-style-checks | no |
| 0.681 | 5. The report it ends with: diff summary, commands run with results, any deviation and design decision, then t (.claude/skills/dcfs-foreman/prompts.md) | process/agent-report | restates |
| 0.674 | 1. Empty the queue and print the brief, then send it to one clerk. Empty output means nothing is queued. ```ba (.claude/skills/dcfs-clerk-batch/SKILL.md) | process/clerk-batches | no |
| 0.668 | Read `AGENTS.md` at the repository root, your generated indexes `docs/rules/reviewer-correctness.md` and `docs (.claude/agents/dcfs-reviewer.md) | agents/rule-index | no |
| 0.666 | You run on every step's diff before it merges (russ, 2026-10-16: the pre-commit review he asked for on 2026-10 (.claude/agents/dcfs-style-reviewer.md) | process/step-review | restates |
| 0.662 | Foreman has two modes. **Orchestrator mode** (today's default) runs a worker plus review/fix rounds and leaves (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.659 | Read `AGENTS.md` at the repository root, your generated indexes `docs/rules/reviewer-correctness.md` and `docs (.claude/agents/dcfs-reviewer.md) | process/step-review | no |
| 0.653 | What `agy` offers (checked 2026-10-19 with `agy agents`, `agy models`, `agy help` and agy's builtin skills): a (.claude/skills/dcfs-foreman/prompts.md) | process/delegate-down | no |
| 0.647 | Read your generated index `docs/rules/reviewer-style-review.md` (the rules no check enforces; `docs/style.md`  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.643 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.635 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/principle-settles-question | no |
| 0.632 | You run on every step's diff before it merges (russ, 2026-10-16: the pre-commit review he asked for on 2026-10 (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.631 | Read `AGENTS.md` at the repository root, your generated indexes `docs/rules/reviewer-correctness.md` and `docs (.claude/agents/dcfs-reviewer.md) | process/style-review-decides | no |
| 0.625 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/track-review-findings | no |
| 0.625 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/track-review-findings | no |
| 0.623 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/live-quota-readings | restates |
| 0.620 | Read your generated index `docs/rules/reviewer-style-review.md` (the rules no check enforces; `docs/style.md`  (.claude/agents/dcfs-style-reviewer.md) | style/structural-style-checks | no |
| 0.618 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/agent-runs-style-checks | no |
| 0.616 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/readonly-jobs-off-claude | no |
| 0.615 | Read your generated index `docs/rules/reviewer-style-review.md` (the rules no check enforces; `docs/style.md`  (.claude/agents/dcfs-style-reviewer.md) | style/precedence-abseil-tips | no |

### unixcoder-base, 100% threshold (0.226): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|

### bge-small-en-v1.5, 90% threshold (0.675): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|
| 0.898 | 1. **Take the block.** Copy the review's findings block verbatim, one finding per line, seven fields, each pip (.claude/skills/dcfs-record-review-findings/SKILL.md) | process/track-review-findings | no |
| 0.897 | Foreman has two modes. **Orchestrator mode** (today's default) runs a worker plus review/fix rounds and leaves (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.886 | **Report** in this order: a one-line verdict (merge as is / merge after the listed rewrites / hold for answers (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.875 | russ, 2026-10-10: "give the code style reviewers more access to asking me questions than most. Since style is  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | restates |
| 0.865 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/delegate-down | no |
| 0.857 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/live-quota-readings | restates |
| 0.857 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-protocol.md) | style/reach-for-abseil | restates |
| 0.857 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-mechanical.md) | style/reach-for-abseil | restates |
| 0.857 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-investigator.md) | style/reach-for-abseil | restates |
| 0.857 | `docs/style.md` says where the pinned Google guides and the Abseil Tips of the Week are, and `docs/abseil-util (.claude/agents/dcfs-implementer.md) | style/reach-for-abseil | restates |
| 0.849 | The claude quota guard reads the subscription's all-models weekly meter (`tools/agents/claude_usage.py`, which (.claude/skills/dcfs-foreman/SKILL.md) | process/live-quota-readings | no |
| 0.842 | 5. The report it ends with: diff summary, commands run with results, any deviation and design decision, then t (.claude/skills/dcfs-foreman/prompts.md) | process/agent-report | restates |
| 0.842 | 1. **Quota first.** `agy -p '/usage'` in the background (for claude, `python3 -I tools/agents/claude_usage.py` (.claude/skills/dcfs-foreman/SKILL.md) | process/dont-start-unfinishable | restates |
| 0.839 | Before anything else, read `AGENTS.md` at the repository root and the rule indexes named below, and read the s (.claude/agents/dcfs-protocol.md) | process/dispatch-prompt | no |
| 0.839 | Before anything else, read `AGENTS.md` at the repository root and the rule indexes named below, and read the s (.claude/agents/dcfs-mechanical.md) | process/dispatch-prompt | no |
| 0.839 | Before anything else, read `AGENTS.md` at the repository root and the rule indexes named below, and read the s (.claude/agents/dcfs-investigator.md) | process/dispatch-prompt | no |
| 0.839 | Before anything else, read `AGENTS.md` at the repository root and the rule indexes named below, and read the s (.claude/agents/dcfs-implementer.md) | process/dispatch-prompt | no |
| 0.839 | When the orchestrator's prompt dispatches you as its bookkeeping clerk (`docs/plan/process.md`, "The orchestra (.claude/agents/dcfs-mechanical.md) | process/orchestrator-context | no |
| 0.834 | Read your generated index `docs/rules/reviewer-style-review.md` (the rules no check enforces; `docs/style.md`  (.claude/agents/dcfs-style-reviewer.md) | process/style-review-decides | no |
| 0.832 | 1. Empty the queue and print the brief, then send it to one clerk. Empty output means nothing is queued. ```ba (.claude/skills/dcfs-clerk-batch/SKILL.md) | process/clerk-batches | no |
| 0.832 | Foreman has two modes. **Orchestrator mode** (today's default) runs a worker plus review/fix rounds and leaves (.claude/skills/dcfs-foreman/SKILL.md) | process/agy-invocation | no |
| 0.830 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-protocol.md) | process/delegate-down | restates |
| 0.830 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-mechanical.md) | process/delegate-down | restates |
| 0.830 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-investigator.md) | process/delegate-down | restates |
| 0.830 | Hand bounded menial chunks to Gemini with the `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`) wh (.claude/agents/dcfs-implementer.md) | process/delegate-down | restates |
| 0.828 | What `agy` offers (checked 2026-10-19 with `agy agents`, `agy models`, `agy help` and agy's builtin skills): a (.claude/skills/dcfs-foreman/prompts.md) | process/delegate-down | no |
| 0.828 | Read `AGENTS.md` at the repository root, your generated indexes `docs/rules/reviewer-correctness.md` and `docs (.claude/agents/dcfs-reviewer.md) | process/step-review | no |
| 0.827 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/readonly-jobs-off-claude | no |
| 0.827 | The claude quota guard reads the subscription's all-models weekly meter (`tools/agents/claude_usage.py`, which (.claude/skills/dcfs-foreman/SKILL.md) | process/readonly-jobs-off-claude | no |
| 0.826 | **Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI (`claude`) when asked: `--backend (.claude/skills/dcfs-foreman/SKILL.md) | process/agy-write-jobs | no |

### bge-small-en-v1.5, 100% threshold (0.546): best flagged

| score | unit (source) | rule | label |
|---|---|---|---|

