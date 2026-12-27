# F1160: late review findings, by seat and model

By Knuth (foreman-13), 2026-11-20, for Main 1129 (row F1160). The question:
how many of each review seat's findings in a later round could have been
raised in an earlier one?

## Data

The data is Hamming's (foreman-26) review runs of five changes. Each run
is a one-shot foreman run whose brief says it has no shell
([captures/no-shell.txt](f1160-late-findings/captures/no-shell.txt)).
Up to four things exist for each run, fewer for a run with no output
or a brief never run, and none of them is committed:

- the report, as `worker.out` under
  `~/.cache/dcfs/foreman-runs/hamming-fNNNNx-SEAT/`;
- the brief, in `~/.cache/dcfs/foreman-prompts/`;
- the reviewed tree, exported as `lanes/lane-14/.review/fNNNNx-tip/`;
- the commit log of that tree, as `lanes/lane-14/.review/fNNNNx.log`.

So the counts cannot be rechecked from the repository alone; a reader can
check a ledger row only against Hamming's copies. What is committed:

- the classified rows ([ledger.tsv](f1160-late-findings/ledger.tsv));
- one line per run ([runs.tsv](f1160-late-findings/runs.tsv)), MERGE runs,
  runs without output and briefs never run included, with the
  letter-to-round map;
- the listing those lines come from
  ([captures/runs.txt](f1160-late-findings/captures/runs.txt));
- the captures cited below.

The letter `x` counts runs, not rounds. A run with no output is not a
round:

- F1146 `d` and `f` produced no output, so `e` is round 4 and `g` is
  round 5.
- F1146 `h` (round 6) is left out: at the cutoff, 2026-11-20 15:24Z, its
  correctness seat had reported FIX but its style seat had no verdict.
- Runs and briefs after the cutoff are outside the data: F1146 `i` and
  F1155 `g`, `h` and `i`. None of their runs is in `runs.txt` (15:24Z);
  of them, only F1155 `g`'s style run (Sonnet) is in `models.txt`
  (15:39Z).
- The captures list files by pattern, so these and F1146 `h` show in
  some of them: `runs.txt` and `models.txt` show the F1146 `h` runs;
  `briefs.txt` shows the briefs of F1146 `h` and F1155 `g`;
  `no-shell.txt` those of F1146 `h` and `i` and F1155 `g`, `h` and `i`;
  `ruling-b.txt` those of F1146 `h` and `i` and F1155 `g`. The 93 briefs
  and 42 exports `cap-search.txt` searched include them. None of them is
  counted.

Each run with output names its model in its `worker.jsonl`
([captures/models.txt](f1160-late-findings/captures/models.txt)):

| Seat | Model |
|---|---|
| correctness | `claude-opus-5-5` |
| style | `claude-haiku-5-5` |
| rules | `claude-opus-5-5` |

The changes are:

| Change | Rounds |
|---|---|
| F1085 | 1 to 11 |
| F1146 | 1 to 5 |
| F1149 | 1 to 6 |
| F1155 | 1 to 6 |
| F1157 | 1 to 7 |

## Method

Round 1 cannot be late, so the ledger holds only rounds 2 and later. Each
finding gets one of three classes:

- **late**: the cited lines, or the defect, were in an earlier reviewed
  tip, and no seat had raised them.
- **re**: a seat raised the finding in an earlier round, and it was still
  open.
- **new**: the material changed in this round.

A line in a file the change does not touch is late where every earlier
tip that holds the file holds the line. Seven late rows cite such a line.
Three come from briefs that asked for the whole change: F1155 round 4
(correctness F3, style 1) and F1146 round 5 correctness F2, whose file
the tips hold from round 2. Four come from F1085 rounds whose briefs did
not (Causes): round 5 style 1 and 2, round 6 correctness B and style 5.
Only those four carry the ledger's "outside the diff" tag, and the
results give the count with and without them.

I classified each finding in two steps. First, a throwaway script, not
kept, compared each cited line's text in the run's tip with every earlier
reviewed tip. Then I read the finding and the earlier tip. A reworded line
can hold an old defect, and an unchanged line can be wrong only because of
something new.

Some reviewers labelled their own findings as earlier or not. No class
rests on a label alone: each was checked against the earlier tips or logs.
Two of Haiku's labels were wrong: F1146 round 4, F7 and F8, quote text
written after round 3. A finding the report cites with no line says so in
the ledger. A path in the ledger's cites column names a file in that
run's reviewed tip, not in this tree, and a file such as `f1085f.log` or
`f1085f.files` in its why column is Hamming's export of that name in
`lanes/lane-14/.review/`.

Some items are not findings: a notes line, a remark, a question, and a
"verify the trailer" item. A finding that only half verifies a trailer is
counted by its other half.

**Commit-body findings.** F1085, F1146 and F1155 reworded their history
between rounds, so a body cannot be traced by its hash. Each was traced
by its quoted text against the earlier rounds' logs; every log was
there. A finding with a late half and a new half counts as late.

## Results

Rounds 2 and later, all five changes:

| Seat | Model | Findings | late | re | new |
|---|---|---|---|---|---|
| correctness | claude-opus-5-5 | 48 | 11 (23%) | 5 (10%) | 32 |
| style | claude-haiku-5-5 | 95 | 47 (49%) | 12 (13%) | 36 |
| rules | claude-opus-5-5 | 3 | 0 | 1 | 2 |

Counting the rows tagged "outside the diff" (1 correctness, 3 style;
files the change does not touch, in F1085 rounds whose briefs did not
ask for the whole change) as not late gives 10 of 48 (21%) for Opus and
44 of 95 (46%) for Haiku.

Late findings by change:

| Change | Opus | Haiku |
|---|---|---|
| F1085 | 5 of 14 | 13 of 26 |
| F1146 | 3 of 23 | 6 of 23 |
| F1149 | 1 of 2 | 9 of 16 |
| F1155 | 2 of 7 | 18 of 24 |
| F1157 | 0 of 2 | 1 of 6 |

Haiku's late share is above Opus's in every change. The run with the
most late findings is F1155 round 6 style: eight of its nine findings
cite material present since round 1 or 2. It is also the only counted
style run whose brief contains the phrase "hunk by hunk" (Rulings). That
is one run; no inference is drawn from it.

## Causes

**A cap on findings.** I found none. I searched 93 briefs and, in 42
rules exports, `AGENTS.md` and `docs/rules/` (26,519 files), the
post-cutoff and never-run ones included, for a limit on findings: a
numeral near "findings", "items" or "issues" after words such as "at
most", "up to", "first" or "limit", or "a cap on findings". Nothing
matched, and no grep failed; a limit written in words ("five
findings") would not match
([captures/cap-search.txt](f1160-late-findings/captures/cap-search.txt)).

**Briefs that do not ask for the whole change.** Only some briefs ask
for every finding in one pass. They word it in several ways, all of them
in the matching lines of
[captures/briefs.txt](f1160-late-findings/captures/briefs.txt):

- F1085: rounds 1 to 10 match none of the three phrases the capture
  searches for ("every finding", "whole change", "one pass"); round 11
  does.
- F1146 and F1149: from round 2.
- F1155: every round.
- F1157: rounds 1 to 6 match; round 7 does not.

Leaving F1085 out, the late shares are 6 of 34 for Opus (18%) and 34 of 69
for Haiku (49%). Inside F1085 they are 5 of 14 (36%) and 13 of 26 (50%).
Both shares are lower with the instruction, Haiku's by one point and
Opus's by more; Opus's F1085 share rests on 14 findings. The F1085 rows
are all from rounds 2 to 10, whose briefs lack the phrases; the other
rows are all from rounds whose briefs have one (F1085 round 11 has the
phrase and no findings; the rounds of the other changes that lack it add
none). The changes differ in more than the instruction, so this is no
control.

**What the style seat reads.**

- The F1146 round-3 export holds the style-review index
  (`reviewer-style-review.md`, 608 lines) and a diff of 302,801 bytes
  ([captures/sizes.txt](f1160-late-findings/captures/sizes.txt)).
- The F1146 round-3 report reads the diff "in sections", and the round-5
  report's glob timed out
  ([captures/reading.txt](f1160-late-findings/captures/reading.txt)).
- `max/claude-haiku-5-5` failed the style screen in the chains
  `s1d-max-haiku-low`, `s1d-max-haiku-medium` and
  `s1d-max-haiku-medium-rep2` (the capture's command names them; `s11`,
  `s10` and `s17` are the units each stopped after).

```capture=docs/plan/notes/f1160-late-findings/captures/style-screen-stops.txt
2026-11-18T11:33:27Z s11 max/claude-haiku-5-5#low scorer 448303e9e9af
  style: recall: at best 35 of 39 proves 0.7805, under 0.81; chain stopped
2026-11-18T13:25:46Z s10 max/claude-haiku-5-5#medium scorer 448303e9e9af
  style: recall: at best 35 of 39 proves 0.7805, under 0.81; chain stopped
2026-11-18T21:04:09Z s17 max/claude-haiku-5-5#medium scorer 448303e9e9af
  style: recall: at best 35 of 39 proves 0.7805, under 0.81; chain stopped
```

Every style run in the data ran `claude-haiku-5-5`
([captures/models.txt](f1160-late-findings/captures/models.txt)).

**Re-raised items.** 12 style and 5 correctness findings raise an item a
seat raised earlier that was still open. One is F1155's capture
`five_hour.py.txt`, which imports `datetime` and never uses it in every
tip from round 1 to round 5; the import is on line 3
([captures/import.txt](f1160-late-findings/captures/import.txt)). Round-2
style finding 1 raised it, citing line 3, and round-5 style finding 1
again, citing line 1. Nothing here shows why such items come back;
ruling (b)'s third part is meant to stop them.

## Slicing the style seat (F1304)

Main asked on 2026-12-01 (row F1304) whether a style seat given fewer
rules catches more of the 47 late findings in round 1. Each change's
round-1 style brief was run again with the style rules split by section
into 1, 2, 4 and 8 slices, one seat per slice, counting the union of the
seats; with ruling (b)'s brief on 8 slices; and, as controls, two plain
reruns and (b) on one seat. Each cell is one run
([captures/slices.txt](f1160-late-findings/captures/slices.txt)), and
its labels map to the rows below:

| Label in the capture | Cell | Model |
|---|---|---|
| `k1` | 1 seat | claude-haiku-5-5 |
| `p2`, `p3` | 1 seat, rerun | claude-haiku-5-5 |
| `k2`, `k4`, `k8` | 2, 4, 8 slices | claude-haiku-5-5 |
| `hb` | (b), 1 seat | claude-haiku-5-5 |
| `(b)+k8`, `k8b` | (b), 8 slices | claude-haiku-5-5 |
| `sonnet (b)`, `sonnetb` | (b), 1 seat, Sonnet | claude-sonnet-5-5 |

The model of each of the 135 runs is in
[captures/slice-models.txt](f1160-late-findings/captures/slice-models.txt):
130 answered on `claude-haiku-5-5` and 5 on `claude-sonnet-5-5`; the CLI
reports one Sonnet run, F1146's, as Sonnet and Haiku both. The Sonnet runs
are (b)'s brief on one Sonnet seat, run for ruling (b) and scored on the
same findings.
The runs are outside the repository, under
`~/.cache/dcfs/foreman-13/jobs/` (`F1298/haiku`, `F1304/haiku` and
`F1160-b`), and the scored copies of their reports under
`lanes/lane-41/.review/f1298/score/`.

| Cell | F1085 | F1146 | F1149 | F1155 | F1157 | Of 47 |
|---|---|---|---|---|---|---|
| 1 seat | 3 | 0 | 3 | 2 | 1 | 9 |
| 1 seat, rerun | 3 | 1 | 1 | 2 | 0 | 7 |
| 1 seat, rerun | 1 | 0 | 1 | 0 | 1 | 3 |
| 2 slices | 2 | 1 | 3 | 3 | 1 | 10 |
| 4 slices | 1 | 1 | 5 | 1 | 0 | 8 |
| 8 slices | 2 | 1 | 5 | 3 | 1 | 12 |
| (b), 1 seat | 2 | 1 | 3 | 0 | 1 | 7 |
| (b), 8 slices | 3 | 1 | 6 | 5 | 0 | 15 |
| (b), 1 seat, Sonnet | 2 | 1 | 1 | 1 | 1 | 6 |

Three runs of one brief caught 9, 7 and 3, so one run per cell cannot
tell a knee from noise, and none is claimed. Main then asked, the same
day, for four more runs per cell, to report the mean and range, and for
the share of each cell's findings that are false or duplicates. Four
more runs of the 23 seats of each change (1 + 2 + 4 + 8, and 8 for (b))
over five changes are 460 runs. The launcher's log ends at its 90th
start, and none of the 90 ran
([captures/repeat-runs.txt](f1160-late-findings/captures/repeat-runs.txt)).
82 ended waiting in admission's queue, refused while the Claude week
stood over its line, and 8 did not start because admission did not
answer within 90 s. Row F1304 holds the repeats open.

**The late findings by rule.** Main's wording, on 2026-12-01, of what
Main called russ's standing rule: "reviews must not sample. Every rule
every time, so mechanize the rule or narrow the slice, never accept
variance." Resampling accepts variance, so Main asked for this list as
the fix. russ's own words for it are not on file, and no rule file homes
it; the nearest is
[mechanize-rules](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/mechanize-rules.md). Row F1304
carries homing it.

Each late finding, the rule it breaks and whether a check could enforce
it is a row of
[late-by-rule.tsv](f1160-late-findings/late-by-rule.tsv): `extend` an
existing check, a `new` one, `none` for judgment, `not-style` for a
correctness finding. Gemini 4 Neon low drafted it, and its
`draft_rule` and `draft_class` columns keep the draft; I checked each row
against the rule files, `tools/repo_shape.py` and
`.github/ci/commit_subjects.sh`. The draft wrote `existing` where the TSV
writes `extend`, counted as the same, so 6 rows changed in substance
([captures/draft-changes.txt](f1160-late-findings/captures/draft-changes.txt)).
The counts by rule are derived from it
([captures/late-by-rule.txt](f1160-late-findings/captures/late-by-rule.txt)):

| Rule | Late | Extend a check | New check | Judgment |
|---|---|---|---|---|
| Google Python guide | 9 | | 8 | 1 |
| comments-are-facts | 8 | | | 8 |
| commit-body | 4 | 1 | | 3 |
| prose-style | 4 | | 2 | 2 |
| evidence-from-captures | 3 | 1 | 1 | 1 |
| function-shape | 2 | | | 2 |
| no-round-narration | 2 | | | 2 |
| numbers-cite-their-source | 2 | | | 2 |
| ported-test-names | 2 | | | 2 |
| where-things-go | 2 | | | 2 |
| bazel-comments | 1 | | 1 | |
| comments-explain-why | 1 | | | 1 |
| comments-length | 1 | 1 | | |
| freeze-python | 1 | 1 | | |
| kernel-citation-form | 1 | | | 1 |
| markdown-style | 1 | | 1 | |
| report-only-observed | 1 | | | 1 |
| Correctness, not style | 2 | | | |
| Total | 47 | 4 | 13 | 28 |

17 of the 47 can be enforced by a check:

- Four by extending one. `long_comment_blocks` does not read `.tla`
  comments, though `tla_comment_lines` exists; `commit_subjects.sh` does
  not ask for a body; `python_frozen` reads tracked `.py` files only, so a
  `.py.txt` capture escapes it; `evidence_from_captures` checks only the
  files a `capture=` block quotes.
- Thirteen by a new one, eight of them Python tooling on Google's rules:
  six by a linter, F1149 Lc-5 by a type checker (its rule fits it
  loosely: Google 3.19.8 is about annotating variables, not rebinding
  parameters) and F1149 Lc-2 by a formatter. Two need a rule line first
  (a lowercase "russ", an even wrap), as no rule says either.

28 need judgment and stay with the seat. Four of the comments-are-facts
eight, F1085 Lb-1, Le-1, Le-2 and Lg-2, are one pattern, prose stating a
tracked setting's current value (`pace_week_pools` on or off), which a
narrow check could flag. Two of
the 47 are correctness findings raised in the style seat.

## Rulings (Main to Knuth, 2026-11-20)

These reached me as messages from Main, which are not in the repository.

- **(a)** Screen the style seat on Sonnet medium and Opus medium over the
  five round-1 briefs, counting how many of the late findings each
  catches in round 1. The ten runs are under
  `~/.cache/dcfs/foreman-13/jobs/F1160-screen/`, outside the repository,
  paced by admission.
- **(b)** Every style brief does three things:
  - walks each changed non-capture file hunk by hunk;
  - reads captures only by their header lines;
  - carries every earlier finding with its outcome and ruling, so a
    declined item is not raised again.

  This is to be homed as a rule file under `docs/rules/process/`, not yet
  written; row F1160 tracks it. Hamming's briefs carry the hunk-by-hunk
  walk from F1146 round 6 and F1155 round 6
  ([captures/ruling-b.txt](f1160-late-findings/captures/ruling-b.txt)).
  Of the counted style runs only F1155 round 6 has the phrase in its
  brief, and it is the run with the most late findings (Results); one
  run, no inference.
- **(c)** Until (a) reports, the round-1 style seat runs twice, and the
  union is sent.
- **The seat's model.** A model that failed its screen has no seat
  (Main). russ chose Sonnet medium for the style seat provisionally,
  until a screen passes (relayed by Main). Main then set the s1e screen
  order: Sonnet medium first, as the screen that decides the seat, then
  Opus medium, then Haiku medium, whose result decides no seat.
