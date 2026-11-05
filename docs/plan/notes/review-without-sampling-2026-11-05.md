# Review without sampling (design, 2026-11-05)

Church (rules effort), at Main's request. Status: a design, to be checked by
the rules reviewer (`docs/rules/process/rules-review.md`, once it lands) and
by Hopper (tooling) and Knuth (model quality) before any of it is built.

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

Measured on origin/main at 11a5e2a2 (2026-11-05). Knuth's nit-round audit,
which says which rule classes each pass missed, is not in the repository
yet. Until it lands, these counts come from `docs/plan/review-findings.tsv`
and from `tools/rules_gen.py`'s reading of the rule files:

- **Rules.** 545 rule files, 29 of them with a check (`mechanized:`), so 516
  have none; 409 of those have a reviewer audience (the rest are for authors
  or the orchestrator only). The unmechanized rules by audience:
  - style-review: 377 (220 of them are the pinned Google guide sections)
  - correctness: 159
  - orchestrator: 98
  - protocol: 19
  - fact-check: 5
- **What the style reviewer is asked to do.** One style reviewer is asked to
  apply up to 377 rules to every change. That is sampling by construction.
- **Findings.**
  - 1454 findings over 116 steps (2026-10-17 to 2026-11-05).
  - 485 of them (33%) came in round 2 or later.
  - 59 of the 116 steps needed more than one round, and 7 needed four or
    five.
- **Late findings, by mechanizable label.** Of the 485:
  - 126 are marked `could` (a check could catch them).
  - 27 are marked `checked` (a check exists and the finding is its failure).
  - 328 are marked `no`.
- **Late findings, by the rule they name** (130 name none):
  - comments (1.9, comments-name-source, comments-are-facts): 35
  - naming and 1.2: 18
  - test-first: 22
  - macros: 11
  - Markdown, commit body and step numbers in comments: 11
  - behave-like-the-backing: 8

A round-2 finding is not always one round 1 skipped, since the fix may have
introduced it. Knuth's audit separates the two cases; until then, these are
upper bounds.

## Design

Three parts, in the order russ's words give them.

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

- **Slice.** A named set of unmechanized rules, written in the rule's front
  matter as `slice: NAME`. Each unmechanized rule with a reviewer audience
  is in exactly one slice.
- **Applies to.** Each slice declares the paths it applies to
  (`applies_to:` globs in a slice file `docs/rules/slices/NAME.md`, which
  `rules_gen` generates with the slice's rules). A slice runs on a change
  when the change touches a matching path. A docs-only change runs only the
  docs slices, and a Python change does not run the C++ slices.
- **Bound.** A slice holds at most B rules, so that one pass checks every
  one of them. B is not known. The existing precedent is the 8 to 13
  questions of an end-of-work checklist (`CHECKLIST_QUESTIONS` in
  `tools/repo_shape.py`), which is a limit on attention, not a measurement.
  Knuth's paired-size screens (part 3) measure B. Until they do, B is 13.
- **Explicit answer.** A slice reviewer's report has one line per rule of
  its slice: the rule id, then `pass`, `finding` or `n/a`, then the evidence
  (the file:line it looked at, or why the rule does not apply).
- **Invariants**, each checkable by a tool:
  - **Coverage.** Every unmechanized reviewer-audience rule is in exactly
    one slice, and no slice exceeds B. `repo_shape` checks this.
  - **Completeness.** A slice report answers every rule id of its slice,
    once. `review_verdict` refuses to record a verdict from a report that
    leaves one out, so a skipped rule is a refusal, not a silent sample.
  - **Applicability.** For a change, the set of slices run equals the set
    whose `applies_to:` matches a changed path. land checks this against
    the recorded verdicts.
  - **Convergence.** The change merges only when every applicable slice's
    deciding verdict is `MERGE` or `MERGE-AFTER-FIXES` on the final tree
    (reviewed-slices, item 3, as russ settled it on 2026-11-05).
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
    passes a 13-rule slice 51% of the time, at 0.90 25%.
  - **Bar.** Misses at most about 8% of trials, and no rule missed on all
    three. Without the floor, at 13 rules (39 trials, at most 3 misses) a
    slice passes 87% of the time at recall 0.95, 44% at 0.90 and 3% at
    0.80. At 8 rules (24 trials, at most 2 misses) the figures are 88%, 56%
    and 11% (binomial, recomputed by Church).
  - **B.** It is measured with the same mutants inside slices of 4, 8, 13
    and 20 rules, paired by mutant and model, with the diff size held fixed.
    The fit is recall against size (logistic, or McNemar between adjacent
    sizes). B is the largest size whose recall is within a set margin of the
    size-4 recall, reported per diff-size band.
  - **Clean twins.** One per slice, answered per rule. Each is adjudicated
    against git and the rules before use: 5 of 7 "clean" C2 units held a
    real should-fix (`docs/plan/notes/model-quality-calibration-2026-11-04.md`,
    section 1). A picky finding in the spirit of the rules is real and goes
    into the key, not into the false alarms (russ, 2026-11-05).
  - **Natural escapes.** Seeded mutants are easier than natural defects. So
    each slice is also calibrated on harvested escapes (F5, and the
    review-findings rows marked fixed), both recalls are reported, and the
    gate is the natural one where escapes are enough.
  - **Many comparisons.** Comparing models across slices uses Holm's
    correction. The per-model bar is the fixed characteristic above, not a
    significance test.

  The chain for a slice lists only models that pass its bar, the cheapest
  first, and Opus where none does.

## Phases

Each phase lands on its own, after review:

1. This note, through the rules review.
2. Coverage. The `slice:` key, slice files and `applies_to:`, the `repo_shape`
   coverage check (test first), and a first partition of the 409 rules.
   Owner: Church.
3. Completeness and applicability. The report format, `review_verdict`
   refusing an incomplete report, and land checking the applicable slices
   (test first). Owner: Hopper.
4. Fan-out. foreman's per-slice dispatch and a chain role per slice. Owner:
   Hopper.
5. Screens, as part 3 says. At most about 3 x 409 mutants before phase 6 shrinks
   the slices, so they are built per slice as each slice lands, the slices
   changes touch most first. Owner: Knuth.
6. Mechanization (F301). Ongoing, in the order of part 1. Each new check
   shrinks a slice. Owner: Church, with each check through tooling's review.

Until phase 4 lands, reviews run as they do now.

## Open

- B, per diff-size band, from phase 5.
- Knuth's nit-round audit (running on Yubaba): which late findings were in
  round 1's tree, touched by a fix or seen earlier, by rule class and
  reviewer prompt size. It replaces the upper bounds above when it lands.
- Whether the 220 Google guide rules keep the style-review audience at all,
  or are mostly mechanized by formatters and linters (phase 6 decides each
  section).
- Cost: N slices per change multiplies the runs. It is bounded by
  applicability and paid on free or local routes. Knuth's screens say which
  routes those are.
