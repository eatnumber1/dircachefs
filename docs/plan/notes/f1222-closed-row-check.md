# F1222: the closed-row check

Row F1222's design. The rule it enforces is
[docs are code](/docs/rules/process/docs-are-code.md) (russ, 2026-11-07: "I
want to have a high quality bar for docs so that we don't amplify slop or
falsehoods in our documentation"). Text about a row that the row's
closing makes false ("not built", "until row F<n> lands", or any other way
of saying "not yet") is a falsehood an agent will act on, anywhere in the
rules (Main's choice, 2026-11-22, of the wide scope, not russ's words).

The check is keyed on the row, not on a phrase. English has unbounded
ways to say "not yet", so a phrase list cannot converge (Main's ruling,
2026-11-22, not russ's words). It works on Markdown blocks (a paragraph,
a list item, a table row, a heading or a front-matter value; "The unit"
below), and proves that each block naming a closed row was changed or
kept; whether the block is true stays review's.

## Scope

A rule source is:

- a rule file, `docs/rules/<topic>/*.md`;
- a template: `docs/rules/<topic>/_sections.md`, `docs/rules/_index-*.md`
  or `docs/rules/slices/_*.md`;
- one of the four hand-written checklists, `docs/rules/checklist-coder.md`,
  `checklist-orchestrator.md`, `checklist-reviewer.md` and
  `checklist-rules-reviewer.md`, which every role reads and whose
  questions link rows (Main's choice, 2026-11-22).

The files rules_gen writes are exempt, as `tools/rules_gen.py`'s docstring
and its `GUIDES` list them: `AGENTS.md`, `docs/style.md`, `docs/design.md`,
`docs/licenses.md`, `docs/plan/process.md`, `docs/plan/orchestrator.md`,
`docs/rules/authors-guide.md`, `docs/rules/index-*.md`,
`docs/rules/reviewer-*.md`, `docs/rules/mechanized.md` and
`docs/rules/slices/NAME.md`.

[Scheduling principles](/docs/rules/process/scheduling-principles.md) has
its own keep-true paragraph (the one that begins "When one of those
rows"), which covers only its own rows and the rules it links. This check
is the wide version, over every row in every rule source.

## Detection

**Closed.** A row's state at a commit is live or terminal, by its status
word, or absent when it has no file there. A terminal status word is
decided by a predicate `followups.is_closed` that the change adds to
`tools/agents/followups.py` beside `is_open` and `is_done`, on the rows
`followups.parse_files` parses (`status_word`). A row is closed by a
range in these cases, by its state at the base and at the tip:

| At the base | At the tip | Closed by the range |
|---|---|---|
| live | terminal | yes |
| live | absent (file deleted) | yes: a deletion closes |
| absent (file added) | terminal | yes: it arrives closed |
| absent | live or absent | no |
| live | live | no |
| terminal | terminal, absent or live | no: it closed before the range |

`not is_open`
would not do (Main's ruling, 2026-11-22, not russ's words): `is_open`
treats only an empty status and `open` as open, so a row moving from
`held` or `reopened` to `done` (F282, F5 and F211 are `reopened`; F745 is
"held until Knuth rules under F1180") would be not open at both ends and
never checked, and a row moving from `open` to `held`, whose work is still
to come and whose "until it lands" sentences are true, would demand keeps
for a live row. A row renamed, or closed and reopened, within the range
is judged by its state at the base and at the tip. The tests, among
others: `held` to `done`, `reopened` to `done`, `open` to a deleted file
and a file added as `done` fire; `open` to `held` does not, and neither
does a file `done` at the base and deleted in the range (it fires under
`--sweep`, below).

The words come from a survey of `status_word` over every row of
`docs/plan/followups/` on 2026-11-22, not from a guess:

| Class | Words (rows) |
|---|---|
| terminal | `done` (218), `deleted` (44), `superseded` (19), `closed` (11), `obsolete` (2), `moot` (2), `void` (1), `merged` (1), `landed` (1), `duplicate` (1), `answered` (1) |
| live | `open` (618), the empty status (10), `reopened` (8), `held` (4), `standing` (1), `shelved` (1), `plan` (1, "open until landed"), `in` (1, "in progress") |

`shelved` (F41, russ: "Shelve") is live: its work may resume, like
`held`. The check refuses a status word in neither set and names it,
rather than guessing its class; adding a word to a set is a reviewed
change to `followups.py`. No row's status word is `withdrawn` or
`folded` today, so neither set lists them.

**Names a row.** A block names row F<n> when it holds the token
`\bF<n>\b`, so F12 never matches inside F1222. These count as naming the
row: a path such as `docs/plan/followups/F338.tsv`, "F1222's", and each
row of a range written "F383-F387" (with a hyphen or an en dash, U+2013)
or "F383 to F387", which the check expands. "row 1222" with no F does not
count; a rule source names rows with the F. A range in any other form is
review's.

Two kinds of F-number are not rows (Main's choice, 2026-11-22, not
russ's words). An audit label qualified by its kind is not a row: the
check drops each match of

```text
\b(crash|tri-state|audit-tristate|audit-crash) F\d+((, | and | or )F\d+)*
```

before it looks for rows, so "crash F1 and F3, tri-state F1 and F4"
(`design-protocol-model.md`) and "audit-tristate F1"
(`comments-name-source.md`) name no row, and nothing outside the rule
sources (the code, `formal/` and `docs/testing.md`, which use these
labels) is renamed. The gaps table of `docs/rules/style/_sections.md`
labels its rows with bare F1 to F6, so the landing change renames them
G1 to G6, and `include-what-you-use.md`'s "(F6)" becomes "(G6)". Its
tests: the gaps table's first column reads G1 to G6, and
`include-what-you-use.md` cites "(G6)". F1 to F6 stay rows, cited bare
anywhere else; F2 is open, F5 and F6 reopened.

**The unit.** The check works on Markdown blocks, not on periods, since
"e.g. ", "i.e. " and "F1190. " would split a sentence: a paragraph, a list
item, a table row, a heading, and each front-matter value (`index_text`,
where "until row F1199 lands" lives, among them) as its own text. A
block's text is its words with whitespace collapsed to one space and its
markup stripped: a list marker (`-`, `*`, `1.`), a table row's pipes, a
heading's `#`s, and for a front-matter value the `KEY: ` before it.

**Changed.** A block is changed when its text differs between the
range's base and its tip, so a rewrap alone is not a change. "The same
change" is the range's net diff, not one commit. Review judges what the
change says, not only that it changed.

**No block is exempt** (Main's ruling, 2026-11-22, not russ's words).
Every block that names a closed row is changed in the range or kept,
citations included. The cost is plain: closing a well-cited row needs a
`Keeps:` line for each block that cites it. Citations that only
attribute get no exemption, for the reason a phrase list fails: whether
an English parenthesis only attributes cannot be decided by a pattern.
These shapes, written with placeholders (NAME and DATE stand for a
speaker and a date), each carry a name, a date and the row:

- "(NAME, DATE: until F468 lands; row F468)"
- "(NAME, DATE: "Yes" to F468; not built until F468 lands; row F468)"
- "(NAME's note on F12, DATE, row F12)"
- "(NAME, DATE: approved; not built until it lands in F1100)"
- "(NAME, DATE: approved; not built until it lands, row F1100)"
- "(NAME, DATE: not built yet; row F1100)"

All but the third hold a not-yet claim. The third is a plain
attribution, and no pattern separates it from the other five.

What guards against a rubber-stamp keep is the report, which puts every
kept block and its keep's reason in front of review.

**The measured cost.** A script that approximates this note's unit and
naming, audit labels dropped, was run on 2026-11-22 from the root of a
checkout at main 50c348326. Its output is
`docs/plan/notes/f1222-closed-row-check/captures/count.txt`. The
script's source (a scratch file in the lane's `.review/`), run from the
root of a checkout at 50c348326, is `count-script.txt` beside it; both
headers name the script's sha256, so the source is the script that ran.
Each capture's header shows its command as run, inside
`bash -o pipefail -c '...'`; the run's command has no pipe, so `pipefail`
changes nothing there. The script is not committed as a file: a Python
file in the tree would be a new tool (Main's choice, 2026-11-22, not
russ's words). To repeat the run, check out 50c348326, copy
`count-script.txt` without its header (every line through the first
`---`) to a file outside the tree, and run `python3 -I` on that file from
the checkout's root:

```capture=docs/plan/notes/f1222-closed-row-check/captures/count.txt
sources 622 blocks naming a row 200
blocks naming a terminal or deleted row 67 in 38 files; 44 rows
```

In 3 of the 67 blocks the only such token is a gaps-table label (F1, F3
or F4) that the landing change renames (above). None of the 67 names
any of the 9 row files that `git log --no-renames --diff-filter=D` finds
deleted in history; each was open when deleted. The 44 rows named are
not the 44 rows whose status word is `deleted` (the survey above): the
two sets share 5 rows. So the landing sweep fixes or keeps about 64
blocks. Its keeps are reviewed one by one, not by sample, by the landing
change's correctness review, since the report lists each with its text
and reason; Main decides any keep the review disputes. After the sweep, a
closing costs one keep per block that names the row and stays true.

**The report.** For each closed row, the check prints each block that
names it, marked changed or kept, with its text, so review sees them all
beside the row; a changed block is printed with its text at the base and
at the tip. It fails on a block that names a closed row and is neither
changed nor kept, giving the file, the line and the row.

## Trailer

A block that stays true is kept by a `Keeps:` line in the body of any
commit of the range. A `Keeps:` line is one physical line of a commit
body that starts at column 0 and matches `^Keeps: F[0-9]+ `; it is never
wrapped, and a line inside a fence, an indented line and a quoted (`>`)
line are not `Keeps:` lines. It may stand anywhere in the body, not only
in the closing trailer paragraph, so `git interpret-trailers` need not
agree. Its grammar:

```text
Keeps: F<n> FILE: REASON
Keeps: F<n> FILE "FIRST WORDS": REASON
```

FILE is the rule source, a path with no space. FIRST WORDS run from the
opening quote to the first `": ` and may not contain it; they match a
block when they are a prefix of its text (above), with their whitespace
collapsed the same way, and must pick one block in that file. With FILE
alone the file must hold one block that names the row. REASON is the rest
of the line, not empty: a short clause saying why the block stays true
with the row closed ("an attribution only", "true of the rule after the
row"), which the report prints beside the block (Main's choice,
2026-11-22, not russ's words). A keep is for one block, so a stale block
next to a true one under the same heading is not kept by accident.

The check fails, naming the line, on a line that starts `Keeps: F` at
column 0 and does not parse (a wrapped prose line that happens to begin
so, as "Keeps: F12 is ..." would, fails and must be rewrapped), on a
`Keeps:` line with no reason, and on one whose row is not closed by the
range, whose file does not exist, or whose words pick no unchanged block
naming F<n>, or more than one. Its tests: a wrapped prose line beginning
`Keeps: F`, a block that starts with a quote, FILE alone with a reason
and without one, a `Keeps:` line inside a fence and an indented one
(neither counts), and each failure above.

A `Keeps:` line is often longer than 72 columns.
`.github/ci/commit_subjects.sh` refuses such body lines today, except
indented, quoted and URL lines and the `Co-Authored-By:` and
`Claude-Session:` trailers (its body-line loop). So the change:

- exempts the lines that match `^Keeps: F[0-9]+ ` in
  `commit_subjects.sh`, the check's own pattern, with a case in
  `tools/commit_subjects_test.sh`;
- adds `Keeps:` to the trailers that
  [commit body](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/commit-body.md) names, `Co-Authored-By`,
  `Weakens:` and `Reviewed-By:`;
- has the closed-row check, and only it, parse `Keeps:` lines.

## Wiring

The check reads trees and diffs as well as messages. In
`tools/agents/merge_lane.py`, the change adds a `gate.run(check, main, ...)`
beside the one for `commit_subjects.sh`, over the same `old..tip` (old is
main's HEAD in merge_lane's checkout, not `origin/main..HEAD`). It runs
main's copy of the check, never the branch's (F218): `check(main, ...)`
runs its command in main's checkout, so a script named by a path there,
as `commit_subjects.sh` is, is main's copy. If the check is Python that
merge_lane imports instead, it goes in `gate_sources()`, which covers
imported files only (`check_gate_source`). Run in main's checkout at old,
the check reads the tip's files as `git show TIP:PATH`, the base's as
`git show OLD:PATH`, and the range's messages with `git log OLD..TIP`;
it reads nothing from the working tree.

In `.github/workflows/ci.yml` it is a step beside the subjects job, over
the same range that job uses (`before..sha` on a push, `base..head` on a
pull request). That job gates nothing (nothing `needs` it), and GitHub CI
is paused (row F392), so the CI step is advisory. merge_lane is the only
gate until CI resumes.

**The landing sweep.** The change that lands the check runs it once in
sweep mode, a flag (`--sweep`) under which a row counts as closed when
the range closes it (the table above), when its status word is terminal
at the tip, or when it has no file at the tip and its file was deleted
in history, whatever its status was then, since a deletion closes (Main's
choice, 2026-11-22, not russ's words). The deleted files come from
`git log --no-renames --diff-filter=D --name-only` over
`docs/plan/followups/`, so a row file renamed away by `git mv`, which
`git log` would otherwise report as a rename and not a deletion, counts
as deleted under its old name. No row file had been renamed at
50c348326: `captures/renames.txt` counts the `R` (renamed) lines that
git's rename detection prints over `docs/plan/followups/`, under
`pipefail`, so its exit covers git as well. To repeat it, run the
header's command, `bash -o pipefail -c` included, from the root of the
main checkout at 50c348326:

```capture=docs/plan/notes/f1222-closed-row-check/captures/renames.txt
0
```

The report prints each deleted row's last status, read from the commit
before its deletion, so review sees how it closed. A `Keeps:` line may
name any such row. A `held` or `reopened` row is live and not swept.
"Changed" is still judged against the range's base. The change fixes or
keeps each block the sweep reports, so blocks about rows closed before
the check existed are seen once. The tests:

- a block naming a row already `done` at the base fails under `--sweep`
  without a keep and passes with one, and the same `Keeps:` line is
  refused without `--sweep`, its row not being closed by the range;
- a block naming a row `done` at the base whose file the range deletes
  is checked under `--sweep` and not without it;
- a block naming a row whose file was deleted before the range is
  checked under `--sweep`, and so is one naming a row whose file was
  renamed to another number before the range.

## Limits

- A block whose work lands while its row stays open (both of F1190's stale
  sentences, below) is outside any row-keyed check and stays review's.
- A block added after its row closed, naming the closed row as not yet
  done, is not caught: the row's closing is not in that range. Review's.
- A changed block passes whatever the change: a one-word fix in a stale
  block passes with its claim still false. The report prints its old
  and new text so that review can judge it.
- The check proves that a block was looked at, not that it is true. So
  docs-are-code.md's text names it for this part, and its `mechanized:`
  does not claim the whole rule; scheduling-principles.md stays
  `mechanized: none`, as its mechanized paragraph (the one that begins
  "`mechanized:` is for the whole rule") requires.

**The evidence, honestly.** F1190's two stale sentences, since fixed,
would not have been caught by this check either:

- The stopgap sentence said the pace-line stopgap "is decided (Main 829)
  and not built yet; Erlang builds it under row F1100" (fixed in
  f0dcbfb79).
- The model sentence said principle 1's order was "decided and not built
  yet", naming rows F948 and F1100 (fixed in 79d394eea).

Both rows were open then and are open now: the work landed under other
changes (the stopgap's own land, and F948's model commits) while the rows
stayed open. Those two sentences no longer exist at main. Sentences of
the same kind remain, about rows still open, and are true while those
rows are: scheduling-principles.md's principle 10 says "All of what
follows is decided but not built yet; Hopper builds" it under row F1197,
which is open. When F1197 closes, the check sees that sentence; if its
work lands first, it is the case of the first limit above.
