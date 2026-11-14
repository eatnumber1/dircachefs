# Screens for every role, as one system (2026-11-14)

Knuth (model quality), row F928. russ, 2026-11-14: "Knuth should be screening
for all of our roles / chains, including fact checks", and "... but try to find
as much commonality as possible so as to save on token cost of screening".
Each role an agent plays gets a keyed screen, and the models it runs are set
from what the screen measures; until a role is screened they stay as they are.
Most roles are chains in `tools/agents/config/model_chains.toml`; two are set
elsewhere: the rules reviewer's model in `docs/rules/process/rules-review.md`
(Opus until a model of another family passes a screen), and the foremen's
where each Claude Code session is started. This note is the design, written
before any new screen is built; the fact-checker screen (F929) is its first
user.

## The roles and their rows

| Role (where its models are set) | Screen today | Row |
|---|---|---|
| dcfs-reviewer | corpus-3, correctness slice | (exists) |
| dcfs-style-reviewer | style-1 | (exists) |
| foremen (each session's start) | none | F898 |
| dcfs-fact-checker | none | F929 |
| dcfs-implementer | none | F930 |
| dcfs-mechanical | none | F931 |
| dcfs-investigator | none | F932 |
| dcfs-protocol | none | F933 |
| dcfs-researcher | none | F934 |
| survey | none | F935 |
| clerk | none | F936 |
| the rules reviewer (`docs/rules/process/rules-review.md`) | none | F937 |

The order is the one Main set: the fact-checker first, since its chain has no
free entry and its checks are the review bottleneck; then by spend; then the
rest. Spend is measured only by job kind: since 2026-11-01,
`cost_model data` gives worker jobs about 309 pool units (percent of a weekly
pool, summed over pools), survey about 95, review and fix about 38.
Foreman's ledger rows record no agent role; `cost_data.TASK_ROLES` folds the
Claude subagent rows' `task_class` (`dashboard_lanes.TASK_CLASSES`) into
`worker`, and `cost_data.CHAIN_WORK` charges the four worker chain roles that
one cost (F938). So the order among the worker roles
(implementer, mechanical, investigator, protocol, researcher) is not
measured; it follows the chains' dispatch defaults until F938 lands, then
the measure.

## What is shared, and what is not

**A combined prompt is excluded.** One answer to one prompt that holds
several roles' instructions, scored by each role's key, would cost one call
instead of several. russ, 2026-11-14: "I think combining _does_ change
results ... The problem is in the prompt in that we have very different
prompts for each role, and a model's attention is only so large." A role's
prompt is a large part of what is screened; asked inside another role's
prompt, a model is screened on a task the role never gives it. So every role
keeps its own prompt, and a model answers each role separately.

What is shared:

1. **Seeded units.** One seeded diff carries several keyed defects at once,
   each in its own role's key: a correctness defect (dcfs-reviewer), a style
   violation (style), a false citation in a comment or a doc (fact-checker), a
   rule overreach in a rule file (rules reviewer). Seeding, snapshots and
   adjudication are paid once per unit; each role asks its own prompt of the
   same snapshot. KEYS already allows it: a row is (unit, slice, kind,
   file_re, text_re), so one unit holds a row per slice.

   **Scoring on a shared unit.** A finding that matches another slice's key
   row on the unit is neither a hit nor an alarm for this slice: a
   correctness reviewer that reports the seeded false citation has found a
   real defect, and counting it as an alarm would punish the better
   reviewer. Only a finding that matches no key row of the unit is an alarm.
   Some units stay clean in every slice, with nothing seeded, so the alarm
   bar is measured on diffs that hold nothing; the report gives alarms on
   those and on the co-seeded units apart. russ's attention point holds for
   the diff as well as the prompt, and the two counts show whether
   co-seeded defects change a role's answers.
2. **Machinery.** `screen_driver.py` runs every screen (snapshot, launch,
   chains, quota, deferral), and `slice_score.py` scores every answer against
   KEYS. No new tool; the new roles add data (KEYS, `map.tsv`, a prompt per
   role) and, where a role's answer is not a review, a scoring mode in
   `slice_score.py` and a test-running mode in `screen_driver.py` (below).
   Both grow Python, so they answer to the Python line-count ratchet that
   replaces F187's freeze (Church is homing it; it is not on main yet). Its
   allowance is checked before F930, the first role that needs the Bazel
   mode.
3. **One answer grammar.** The F903 grammar (`file:line | what | fix`,
   `remark | ...`, `none`; defined in `tools/agents/review_findings.py` on
   F903's branch, not on main yet) is the answer form of every reviewing
   role, the fact-checker and the rules reviewer included: a false citation
   is a finding at the citing line. The roles that produce work, not a review,
   are scored on the work (below), so their prompts are unchanged.
4. **Answers stored once, re-scored, never re-asked.** Each run keeps its
   raw `worker.out` under RUNS/TAG/unit. A change of a rule, a key or the
   scorer re-scores the stored answers (F872; Main 726: no stored pass, fail
   or stop is authority, the current scorer recomputes it). A unit is asked
   again only when its snapshot or its role's prompt changes, under a new
   tag (Main 746).
5. **The implication order** and **the stop-now rule**, below, across all
   screens.
6. **Token cost per role and per model per role**, below.

## Scoring by kind of role

- **Reviewing roles** (dcfs-reviewer, style, fact-checker, rules reviewer):
  as today. A positive is a hit when a finding names the keyed file and the
  keyed text; a clean unit with a finding is an alarm; one-sided 95%
  Clopper-Pearson bounds against the bar of
  `docs/plan/notes/slice-screen-bar-2026-11-06.md`.
- **The fact-checker** (F929): units are citations in a diff's comments and
  docs, seeded false three ways (the cited line moved; a stale version,
  where the line has moved since the cited tag; a claim the cited lines do
  not make) and kept true in the rest, at about one false per true, as the
  labelled set of `docs/plan/notes/citation-screen-2026-10-24.md` (39
  citations, 19 wrong and 19 right) already is. That set is the seed of its
  KEYS. Its prompt is the fact-checker's brief, unchanged.
- **The researcher** (F934): a unit is a question whose answer is keyed as
  facts, each with its source. The note's claims are read in the same
  grammar as findings (`source:line | claim`): a keyed fact stated with a
  source that matches is a hit, a claim cited to a source that does not say
  it is an alarm. The fact-checker's citation units serve both, read in
  opposite directions. A model that fails the fact-checker screen is not
  screened as a researcher (implications).
- **Survey** (F935): a unit is a question with a keyed answer set (every
  place in a tree that does a thing); recall and false hits on the listed
  `file:line` items, in the same grammar.
- **Implementing roles** (implementer F930, mechanical F931, investigator F932,
  protocol F933): units come from the repository's own history. Every step lands
  as a tests commit that fails and an implementation that makes it pass
  (test-first); the unit is the tree before the step, with the step's text as
  the task, and its key is the tests commit, hidden from the model. The score is
  whether the hidden tests pass on the model's change, plus the fast suite.
  Running them is new work for `screen_driver.py` (it already owns snapshots),
  and it is the costly part: one Bazel run per answer, so these units are few
  and small. At that size the screen rules models out; it cannot prove a high
  pass rate. With 10 units, 10 of 10 proves a pass rate of at least 0.74
  (one-sided 95% Clopper-Pearson) and 9 of 10 at least 0.61; 20 of 20 proves
  0.86. So the bar for these roles is: 9 or 10 of 10 admits the model to the
  chain as provisional, its later steps' review outcomes (fix rounds, findings
  per step, from the ledger) deciding it; 7 or fewer of 10 rules it out; 8 of 10
  (proving only 0.49) asks 10 more units, and then 18 or more of 20 (proving
  0.72) admits it as provisional and 17 or fewer rules it out. Mechanical units
  are warning-fix and boilerplate steps; protocol units touch the write-through
  protocol, the dirty set, identity or recovery; investigator units are flaky or
  puzzling failures with a keyed root cause, scored as a review is (its
  conclusion is a finding).
- **Clerk** (F936): units are bookkeeping batches with the expected edit as
  the key; the earlier clerk screens' corpora (`clerk-c1-out` and
  `clerk-c2-out` under `~/.cache/dcfs/screen-keys/`) are the start.

## The implication order

A screen a model would fail is cheapest found first, and a screen whose failure
implies another's is run first, so the other is skipped. The implications are
data, one row each with its reason, in
`tools/agents/config/screen_implications.tsv` (F928): `failed`, `skipped`,
`ground` (construction or empirical), `reason`, `status` (for an empirical row:
assumed, tested-once with its model and tag, or refuted). The driver reads it
before it launches a unit and refuses the units of a skipped screen. The first
rows:

| Failed | Skipped | Ground | Reason |
|---|---|---|---|
| implementer | protocol | construction | the protocol units are implementer units, drawn from the same history, on the protocol's code |
| fact-checker | researcher | construction | the researcher units' claims are the fact-checker's citation units, read the other way |
| correctness | protocol | empirical | a protocol step is correctness on the subtlest invariants |
| correctness | rules reviewer | empirical | a rules review judges what a rule makes code do |
| mechanical | implementer, investigator, protocol | empirical | the mechanical units are the easiest implementing tasks |

A row that holds by construction follows from what the units are, and needs
no test while the units are built that way. An empirical row is argued, not
shown, and has one of three states: assumed; tested-once (one model that
failed the first screen was run through the second anyway and failed it
too, recorded with the model and the tag), which fails to refute the row
and no more; or refuted (such a model passed the second screen), and the
row is removed. No number of failures makes an empirical row proven, so the
driver runs one failing model through each empirical row's second screen
per new corpus. The order to run screens in is then by
expected cost to rule a model out: the cheapest screen with the most
implications first (a review unit costs one answer; an implementing unit
costs an answer and a Bazel run).

## Stop-now across screens

The early-failure rule (F820, `slice_score.py --stop-now`) stops a screen
once even every open positive caught would leave recall_lo under the bar.
It gains the other side, its mirror: a screen stops as a pass only when
recall_lo stays at or above the bar even if every open positive is missed,
and the open clean units cannot raise the alarms above the alarm bar even if
every one of them alarms. Until both hold the screen is undecided and runs
on. A model is decided per role,
either way, as early as the data allow, and a failure applies the
implications at once. Chains stopped under the rule stay stopped (Main 728).

## Token cost per role

Every screen run's tokens are in its foreman ledger row. The screen report
gives, per role and per model per role: tokens and pool units spent, units
asked, units skipped by implications and by stop-now, and the cost avoided
(units not asked times the role's mean cost per unit). The savings are then
measured: shared units (seeding paid once), stop-now and implications each
show what they saved. The production side, spend per agent role, needs
foreman's rows to record the role and `cost_model data` to report by it
(F938).

## Building order

1. F928: `screen_implications.tsv` and its reading in `screen_driver.py`;
   the decided-pass side of stop-now in `slice_score.py`; the cost report.
2. F929, the fact-checker screen, on shared units: corpus-3's diffs gain
   seeded citations where they carry comments, beside the 39-citation set.
3. The worker roles in the order above, then survey, clerk and the rules
   reviewer.
