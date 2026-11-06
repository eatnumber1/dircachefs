# Review without sampling (design, 2026-11-05)

Church (rules effort), at Main's request. Status: a design, to be checked by
the rules reviewer (`docs/rules/process/rules-review.md`) and by Hopper
(tooling) and Knuth (model quality) before any of it is built.

## Intent

russ, 2026-11-05: "Sampling variance should not exist because sampling should
not occur. Our rules should all be followed all the time. If sampling is
happening it means we need to focus more on mechanization or split the
reviewers into multiple more narrowly focused reviewers so the sampling
stops."

A review samples when the reviewer holds more rules than it checks on a
change, so which rules it checks varies from pass to pass. The repeated
review rounds are that variance made visible: a rule a pass skipped turns up
as a finding in the next pass. The fix is to remove the sampling, not to
steady it. So Main's idea of keeping the same reviewer model per change is
dropped: it would make the same rules get skipped every time, which treats
the symptom.

## What the repository shows

Measured on origin/main at 11a5e2a2 (2026-11-05), from
`docs/plan/review-findings.tsv` and from `tools/rules_gen.py`'s reading of
the rule files:

- **Rules.** 545 rule files, 29 of them with a check (`mechanized:`), so 516
  have none; 409 of those have a reviewer audience (the rest are for authors
  or the orchestrator only). The unmechanized rules by audience:
  - style-review: 377 (220 of them are the pinned Google guide sections)
  - correctness: 159
  - orchestrator: 98
  - protocol: 19
  - fact-check: 5

  The 107 unmechanized rules for authors or the orchestrator only are
  applied from memory and have no reviewer; this design does not cover them.
  F559 mechanizes them or moves them to checklists.
- **What the style reviewer is asked to do.** One style reviewer is asked to
  apply up to 377 rules to every change. That is sampling by construction.
- **Findings.** The ledger has 1494 rows over 115 steps (2026-10-17 to
  2026-11-05). 44 of them have severity `none` (a clean round, not a
  finding), which leaves 1450 findings.
  - 484 of them (33%) came in round 2 or later.
  - 58 of the 115 steps needed more than one round, and 7 needed four or
    five.
- **Late findings, by mechanizable label.** Of the 484:
  - 126 are marked `could` (a check could catch them).
  - 27 are marked `checked` (a check exists and the finding is its failure).
  - 327 are marked `no`.
  - 4 carry another label (two open rulings, one `yes`, one `partly`).
- **Late findings, by the rule they name.** The rule column is free text,
  so each group is a case-insensitive match on it, taken in this order:
  - none (`-` or empty): 129
  - comments (`1.9` or `comments-`): 65
  - test-first (`test-first`): 29
  - naming (`1.2` or `naming`): 24
  - Markdown, commit body and step numbers in comments (`markdown`,
    `commit-body`, `commit body` or `step-numbers`): 18
  - macros (`macro`): 13
  - behave like the backing: 9
  - every other rule: 197

A round-2 finding is not always one round 1 skipped, since the fix may have
introduced it. Knuth's nit-round measurement
(`docs/plan/notes/nit-rounds-2026-11-05.md`) separates the cases for the 51 of
138 late findings it could classify:

- About 45% were missed by an earlier pass.
- About 40% were introduced by fixes.
- About 15% were repeats after a change.
- Moving goalposts were two cases.

Round-1 recall, given per step as bounds, spans 0.13 to 1.0. The missed findings
fall in the classes counted above: needed tests (6), comments (5), macros
(2), naming and duplicate code (2).

## Design

Three parts, in the order russ's words give them. The framing, agreed by
Main with russ on 2026-11-05:

- **Stateless reviewers.** A reviewer is a fixed prompt, tailored to its
  rules and kept in the repository, run fresh on each change. Anything a
  reviewer "learns" becomes rule text or an example, never reviewer memory,
  which drifts and breaks cold boot.
- **Shrink first, then slice one area.** First make the problem smaller:
  F301 mechanizes the knowable classes, F300 condenses mechanized rules out
  of the prompts, and the rule report prunes dead rules. Then slice what
  remains, starting with one area, the style-review index, measured before
  and after, not everything at once.

### 1. Every knowable rule becomes a check (F301, with F300)

F301 (review scaled to risk, recurring nit classes mechanized) and F300
(condensed prompts) were cut on 2026-10-30. Both are restored with this
note.

- **Mechanize the knowable rules.** A rule is knowable when its violation
  is decidable from the tree, such as a word, a pattern, a link, a format, a
  front matter field or a structural fact. Each such rule becomes a check:
  a `repo_shape` check, a style matcher, clang-tidy or a gate. The rule's
  `mechanized:` names the check.
- **Order of work.** The `could` findings come first, by how often their
  rule class appears in late rounds (the counts above). Next come the
  formatting and naming sections of the Google guides that existing tools
  (clang-format, clang-tidy's `readability-identifier-naming`, ruff or
  pylint for Python) decide.
- **Condensed prompts (F300).** A mechanized rule leaves every reviewer's
  prompt, as the reviewer indexes already do. A reviewer is never asked to
  re-check what a check decides.

### 2. The rest is split into reviewer slices that check every rule

This is the specification. The names are new and are written for checking.

- **Slice.** One reviewer per coherent rule family, such as error handling,
  tests, citations or protocol invariants: a named set of unmechanized
  rules, written in the rule's front matter as `slice: NAME`. Each
  unmechanized rule with a reviewer audience is in at least one slice.
- **Applies to.** Each slice declares the paths it applies to
  (`applies_to:` globs in the slice's template `docs/rules/slices/_NAME.md`,
  from which `rules_gen` generates `docs/rules/slices/NAME.md` with the
  slice's rules). A slice runs on a change when the change touches a matching
  path. A docs-only change runs only the docs slices, and a Python change does
  not run the C++ slices.
- **Sized by measurement.** A slice is as large as its reviewer can check in
  full, and no larger. The F216 mutation screen (part 3) seeds violations of
  each rule in the slice and checks that the slice's reviewer catches them.
  A slice that falls short is split, down to one rule per reviewer for the
  hardest rules. A first cut needs a starting size, B. The precedent is the
  8 to 13 questions of an end-of-work checklist (`CHECKLIST_QUESTIONS` in
  `tools/repo_shape.py`), which is a limit on attention, not a measurement.
  So B starts at 13, and Knuth's paired-size screens (part 3) measure it.
- **Explicit answer.** A slice reviewer's report has one line per rule of
  its slice: the rule id, then `pass`, `finding` or `n/a`, then the evidence
  (the file:line it looked at, or why the rule does not apply).
- **Invariants**, each checkable by a tool:
  - **Coverage.** Every unmechanized reviewer-audience rule is in at least
    one slice, and each slice has passed its screen or is marked
    unscreened. `repo_shape` checks this.
  - **Completeness.** A slice report answers every rule id of its slice,
    once. `review_verdict` refuses to record a verdict from a report that
    leaves one out, so a skipped rule is a refusal, not a silent sample.
  - **Applicability.** For a change, the slices run include every slice
    whose `applies_to:` matches a changed path. land checks this against
    the recorded verdicts.
  - **Convergence.** The change merges only when every applicable slice's
    two families (part 3) both give a deciding verdict of `MERGE` or
    `MERGE-AFTER-FIXES` on the final tree (reviewed-slices, item 3, as russ
    settled it on 2026-11-05).
- **Re-review scope (decided by Main, 2026-11-05).** Every round re-runs
  every applicable slice on the whole change, as mechanized checks already
  do. Knuth's measurement suggested scoping a round after a fix to the fix's
  diff, since about 40% of late findings are made by fixes. But scoping
  drops the findings an earlier pass missed, about 45%. Accepting that loss
  contradicts russ's ruling that the rules are followed all the time, and no
  screen bar can prove zero misses. Scoping is only a cost optimization, and
  the slices are narrow and run on free routes. It is revisited only if the
  measured cost of a round shows that whole-change re-review does not pull
  its weight, and then it goes back to Main.
- **Interactions.** One small cross-cutting pass checks how rules interact
  across slices, which no single-family reviewer sees. It is answered per
  question like a slice.
- **Judgment.** The correctness reviewer's work is judgment as well as
  rules: invariants, races and test quality. It keeps a slice of its own,
  answered per rule like any other, plus a free-form part for what no rule
  names. A finding in that part is a candidate for a new rule, put through
  the rules review.

### 3. Slices run in parallel on the cheap routes that hold them

- **Dispatch (Hopper).** foreman fans one review out into one run per
  applicable slice, in parallel, and joins their reports. Each slice is a
  role in `model_chain`, so it is routed like any role, under the existing
  concurrency limits (NVIDIA one at a time, F161).
- **Screens (Knuth, 2026-11-05).** Explicit per-rule answers remove the
  sampling of attention. They do not remove model nondeterminism or the
  variety of violations, so a slice's screen is statistical, with its
  operating characteristic fixed in advance:
  - **Mutants.** Three seeded violations per rule, at different sites and
    in different forms, one run each. One mutant per rule would be one
    trial: a rule caught once has a 95% lower bound on recall of 0.025. And
    "catch every mutant" fails good models: at per-rule recall 0.95 a model
    passes 13 mutants (one per rule) 51% of the time, at 0.90 25%.
  - **Bar.** Misses at most about 8% of trials, and no rule missed on all
    three. Without the floor, at 13 rules (39 trials, at most 3 misses) a
    slice passes 87% of the time at recall 0.95, 44% at 0.90 and 3% at
    0.80. At 8 rules (24 trials, at most 2 misses) the figures are 88%, 56%
    and 11% (binomial, recomputed by Church). Knuth's derivation
    (`docs/plan/notes/slice-screen-bar-2026-11-06.md`) keeps this bar. What
    a pass proves depends on the slice's size (one-sided 95% Clopper-Pearson
    bounds on the worst passing score): slice recall of at least 0.81 at 13
    rules (36 of 39), 0.76 at 8 (22 of 24) and 0.66 at 4 (11 of 12).
  - **Two families per round.** At the 13-rule bound (Knuth's simulation takes
    recall 0.79 and a 0.4 chance that a fix adds a violation) one model per
    round leaves about 0.3 escapes per change with 3 violations and no blind
    spot, and 0.93 with 8 violations and a 5% blind spot per model, because a
    change merges after one clean pass. So each applicable slice is answered
    in every round by two screened model families, and the change merges only
    when both are clean: 0.05 and 0.11 escapes per change in the same two
    cases, for no more seeds. Smaller slices prove less, so their escapes are
    higher at the bound. The aim is 0.05 to 0.1 escapes per change (Main,
    2026-11-06, adopting Knuth's derivation, which settles the bar without
    russ: it was derived, not chosen). Reviewers reach "every rule every time"
    only through mechanization (part 1, Backus); slices bound the escapes of
    what is left, they do not remove them.
  - **B.** It is measured with the same mutants inside slices of 4, 8, 13
    and 20 rules, paired by mutant and model, with the diff size held fixed.
    The fit is recall against size (logistic, or McNemar between adjacent
    sizes). B is the largest size whose recall is within a set margin of the
    size-4 recall, reported per diff-size band.
  - **Clean twins.** One per slice, answered per rule. Each is adjudicated
    against git and the rules before use, since a unit keyed clean can hold
    a real should-fix (Knuth, 2026-11-05). A picky finding in the spirit of
    the rules is real and goes into the key, not into the false alarms
    (russ, 2026-11-05). The twin's false-alarm bar is loose in the screen,
    since one twin per slice proves only a per-answer false-alarm rate of
    at most 0.21; the rate that matters is at most 0.5/N, N being the rule
    answers per round (0.019 at 26, 0.0064 at 78), and it is measured from
    the ledger's declined findings (Knuth's derivation). A twin's flag is
    checked by hand before it counts: on the C2 screen Opus flagged 6 of 8
    presumed-clean merged units, and all 6 were real.
  - **Natural escapes.** Seeded mutants are easier than natural defects. So
    each slice is also calibrated on harvested escapes (F5, and the
    review-findings rows marked fixed), both recalls are reported, and the
    gate is the natural one where escapes are enough.
  - **Many comparisons.** Comparing models across slices uses Holm's
    correction. The per-model bar is the fixed characteristic above, not a
    significance test.

  The chain for a slice lists only models that pass its bar, the cheapest
  first. Where none does, Opus included, the slice is split further.

  The blind fraction and the fix-introduced rate the bar assumes are
  measured (from harvested escapes and the per-round findings) before any
  retune of the bar or of the two families (Main, 2026-11-06).

## Phases

Each phase lands on its own, after review:

1. This note, through the rules review.
2. Shrink. F301 mechanizes the knowable classes in the order of part 1, F300
   condenses the mechanized rules out of the prompts, and the rule report
   prunes dead rules. Owner: Church, with each check through tooling's
   review. It continues after the later phases start, and each new check
   shrinks a slice.
3. One area. The style-review index is cut into families: the `slice:` key,
   slice files and `applies_to:`, and the `repo_shape` coverage check (test
   first). The baseline is measured first: the late-round findings and
   recall of today's single style reviewer. Owner: Church.
4. Completeness and applicability. The report format, `review_verdict`
   refusing an incomplete report, and land checking the applicable slices
   (test first). Owner: Hopper.
5. Fan-out. foreman's per-slice dispatch and a chain role per slice. Owner:
   Hopper.
6. Screens (F216), as part 3 says, for the style-review slices first,
   split where they fall short, then measured against the baseline of
   phase 3. Owner: Knuth.
7. The other areas, one at a time, each measured before and after:
   correctness, protocol, fact-check. At most about 3 x 409 mutants in all,
   before phase 2 shrinks the count.

Until phase 5 lands, reviews run as they do now.

## Open

- B, per diff-size band, from phase 6.
- The 87 late findings Knuth could not classify, because their steps were
  squashed: the shares above are of the other 51.
- Whether the 220 Google guide rules keep the style-review audience at all,
  or are mostly mechanized by formatters and linters (phase 2 decides each
  section).
- Cost: N slices per change, each answered by two families, multiplies the
  runs. It is bounded by applicability and paid on free or local routes.
  Knuth's screens say which routes those are.
