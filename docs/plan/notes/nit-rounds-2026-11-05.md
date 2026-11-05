# Is the nit loop a loop? (2026-11-05)

Knuth (model quality), for russ's question of 2026-11-05: "Is the nit loop
actually infinite? Because if it's actually noticing different things each
time it's not actually a loop and it's just taking many passes to notice
everything."

## Method

Every finding of round 2 or later is put in one class:

- **a**: missed by an earlier pass; the text it names was there in round 1.
- **b**: introduced by a fix made between rounds.
- **c**: contradicts or exceeds the rule's intent (moving goalposts).
- **d**: a narrower reading of a loosely written rule, and a correct one.
- **e**: an earlier round named the same text; "same request" or a
  "different request" after the text was changed.

Under russ's ruling of 2026-11-05 ("Let's not punish picky reviewers as
long as they are consistent with the spirit of our rules"), a picky finding
in the spirit of the rules is a or b, not c.

The sources are `docs/plan/review-findings.tsv`, git history and the
reviewer indexes as of each round's date. Ten ledger steps with three or
more rounds were classified by a worker on a free route (the evidence
commits are in its per-finding table); the judgments of c and d, and the
recent cases (25.99, F297, F513, F496, the capacity note, the MiniMax
meter), are mine.

## Result

138 findings of round 2 or later, from the same reviewer role as an
earlier round, in the ten steps:

| Class | Findings |
|---|---|
| a, missed | 24 |
| b, fix-introduced | 19 |
| e, same request | 2 |
| e, different request after a change | 6 |
| c or d | 0 |
| unknown | 87 |

The unknowns are findings on steps squashed before they reached main, so
the reviewed intermediate text is gone and a cannot be told from b.

The recent cases add, by round:

| Step | Findings per round | Late classes |
|---|---|---|
| 25.99 (style) | 15, 2, 0 | b, b |
| F297 | 3, 1, 0 | a |
| F513 | 5, 0, 0 | none |
| F496 | ..., 1 (round 2), 1 (round 4) | b; c (declined) |
| capacity note | five rounds | d likely, not proven |
| MiniMax meter | eight rounds | round 8: b |

Of the 51 classified findings, about 45% are a, 40% b and 15% e, with no c
or d; the recent cases add one c (declined) and one likely d.

## Convergence and per-pass recall

| Step | Findings per round | Model per round | Round-1 recall, bounds |
|---|---|---|---|
| 25.83 | 12, 8, 8 | style Haiku high | 0.44 to 0.80 |
| 25.87 | 14, 6, 7 | style Haiku high | 0.54 to 0.93 |
| 25.83-S1 | 13, 10, 4 | style Haiku high | 0.50 to 1.0 |
| 26.46 | 41, 6, 4, 1 | Argon, Haiku, Opus; then Argon; then Opus | 0.82 to 1.0 |
| 25.52 | 9, 8, 10, 3 | Sonnet | 0.33 to 0.69 |
| 25.48 | 2, 5, 8 | Sonnet | 0.13 to 0.22 |
| 25.49 | 4, 4, 6 | Sonnet | 0.33 to 0.80 |
| 25.53 | 7, 3, 4, 2 | Sonnet | 0.78 |
| 25.58 | 7, 3, 10, 13, 6 | Sonnet, Sonnet, then Opus | 0.33 to 0.78 |

Recall is round 1's findings over the union of round 1 and every later a;
the lower bound counts the unknowns as a, the upper as b. 25.166 is left
out because its later rounds are a different role (correctness after
style). Rounds by a reviewer that had no earlier round on the step are left
out of the counts for the same reason: 26.46's fifth round
(`foreman-review`, 24 findings), 25.53's fifth ("Sonnet (fresh)", 4) and
25.49's re-review of 2026-10-20 (`dcfs-style-reviewer`, 5).

- Most steps converge, but slowly, and three do not within their rounds:
  25.48 rises 2, 5, 8 (missing tests, class a), and 25.58 rises when Opus
  takes over from Sonnet in round 3 (two macro blockers Sonnet missed,
  class a, and five b from the fix).
- A single pass finds between a third and four fifths of what the passes
  together find. Two reviewers of the same model and prompt do not see the
  same things: that is the sampling russ named.
- The prompt is large. The style reviewer's index was 573 lines with 374
  rule links from 2026-10-23; the capacity note's round-1 prompt was 587
  lines with 379 rule links. Before 2026-10-23 there was no index and the
  reviewer read `docs/style.md` whole.
- The missed (a) findings fall in the rule classes Church counted: tests
  that a change needed (6, from test-first and test quality), comments
  (1.9, comments-invariants, comments-name-source: 5), macros (2),
  naming and duplicate code (2), timers (1), step numbers in comments (1).

## What it implies

The loop is not a loop. Almost every late finding is real: a defect an
earlier pass missed or a fix made. Moving goalposts were two cases, and one
of them was declined.

- **Remove the cap.** A round that finds real defects is worth running, and
  the findings are not repeating. The cap only stopped real findings from
  being heard; it is why 38 landings that hit it are being resumed (russ,
  2026-11-05: "I also want all the changes that hit the loop cap's reviews
  resumed").
- **Raise per-pass recall**, which is where the rounds come from: a pass
  that sees half of the defects needs about as many rounds as there are
  halvings. That is Church's design (review without sampling): mechanize
  the knowable rules, split the rest into slices small enough to be checked
  rule by rule with an explicit answer per rule, and screen models per
  slice.
- **Scope the re-reviews.** About 40% of the late findings are made by the
  fixes, so a round after a fix should check the fix's diff against every
  applicable slice. A full re-review is needed only while a pass still
  samples, which is what the slices end.

All three, then: the first now, the second and third with the slices.

## Limits

87 of 138 findings could not be classified, because the steps were
squashed; the shares above are of the 51 that could. The rounds mix models
and roles, so a recall bound is per step, not per model. The ledger does
not record the prompt each round was given, so the index size is the
index of that date, not the measured prompt.
