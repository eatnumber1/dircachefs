# Review records as cached actions (design, 2026-11-07)

Hopper (tooling). Asked by Main (msgs 583, 602); rulings in msgs 603,
609 and 629.

## The problem

A review verdict is recorded against a tree. Any rebase changes the tree, so
a rebased branch has no verdict until someone carries it:

- `review_verdict.rebased_entries` carries by `git patch-id --verbatim`
  (land's regate does it mechanically), and refuses what that cannot prove:
  a branch that edits a ledger row (F645) and a rebase that changed only
  context lines. The patch-id hashes the context lines, so it differs
  whenever main changed a line near a hunk.
- The refusal falls to Lamport, who reads the delta by hand and records
  it (2026-11-07: Gray's D1, identical +/- lines and a different patch-id;
  my own land, three carries by hand, each racing the next push to main).
  One person records for every lane: a bottleneck at load 2.7.
- The same keying makes the ledgers hard: `followups.tsv` and the findings
  table are single files, so every branch that adds a row conflicts, and the
  union merge driver duplicates rows on rebase (F632, F722).

## The framing: a review is a build action

A build action is keyed by its inputs and cached, never "carried". A review
has inputs too. The key is what the reviewer judged, not the commit it sat
on:

```text
key   = (delta_id, rules_version, role, model)
value = (verdict, round, reviewed, date)
```

- `delta_id`: the hash of the branch's own change, normalised so a rebase
  does not move it (below).
- `rules_version`: the hash of the files the role is told to read (its
  `docs/rules/reviewer-*.md` and the indexes it names). A changed rule
  misses, as a changed compiler flag does.
- `role`, `model`: as today. A deciding round is the last round of the key's
  role; "show" asks, per required role, for a passing deciding record.

A record is a fact about a delta and is written once. It names no tree and
is never rewritten, so there is nothing to carry. What replaces "carry" is
a predicate evaluated when land (or `show`) asks whether the record applies
to *this* base:

```text
applies(record, base_now) =
    independence(record.base, base_now, delta)
```

where `record.base` is the base the reviewer read. Cache hit: a record with
the key whose predicate holds. Cache miss: no record, or the predicate fails.
A miss is a delta read (the cheapest admitted route, then the non-Claude
style pass), and its result is a new record under the same key with the new
base. No human writes a carry; the machine evaluates the predicate every time
and prints why it held.

## delta_id

For the branch's commits over its merge base with main, outside nothing:

1. `git diff -U0 --no-renames --text BASE..TIP`, per file, hunk header
   line numbers dropped.
2. Per file: path, mode, then the sorted `+` and `-` lines (sorted, so
   reordering hunks cannot move it; the multiset is what was reviewed
   together with the path).
3. Hash the files in path order.

Zero context is the point: context is the base's, not the branch's. Lamport's
hand check was exactly this (the sorted +/- lines of `git diff -U0`, same
md5). Two deltas with the same id add and remove the same lines in the same
files. It is a stricter-in-content, looser-in-position id than patch-id.

Ledger rows are in the delta like any other line: with one file per row (the
redesign below) a row is a new file, which no other branch touches, so F645
does not arise.

## When may a carry be mechanical?

`independent(old_base, new_base, delta)` holds when main's own change
`old_base..new_base` cannot have changed the meaning of what the reviewer
judged, which this design decides by what git and the presubmit already
decide. The bar is one for all code (russ, 2026-11-07, via Main msg 609:
"I want a high quality bar everywhere"): no row depends on the path.

Main's change since the reviewed base, and the carry:

- It touches no file the delta touches: mechanical.
- It touches a file the delta touches but no line of the delta's hunks, nor
  within the three context lines (zero-context disjoint: git merges it with
  no conflict and no fuzz): mechanical.
- It touches lines within the delta's context window and none of the changed
  lines (Gray's D1): a small delta read, everywhere. The reviewer reads
  main's change against the delta's lines, not the branch again.
- It touches a changed line, renames or deletes a file of the delta, changes
  a file by mode (on either side), or the rebase conflicts: a miss, a delta
  read of the resolution.
- The merge of main's change into the reviewed commit is not the branch's
  tree (the delta_id is a multiset of lines, so two edits can share one): a
  miss.
- A later deciding round of the delta did not pass: a miss.
- A ledger row is a line like any other (Main, msg 629): rows added to
  an append-only ledger commute with main's, an edited row is carried
  unless main changed it or a line within three of it.
- `rules_version` differs: a miss, for the role whose rules changed only.

Why this is sound enough. The reviewer's judgement is of the delta: whether
the added and removed lines are right. A change in main that shares no
changed line with the delta cannot alter that, textually. What it can alter
is the integration (a renamed function the new lines call): that is not the
reviewer's evidence at all, it is the presubmit's and the check's, which land
runs on the rebased tree anyway (step 3 over `//...`, then the check of
step 4). The mechanical carry therefore never replaces a test with a
judgement; it only stops asking a person to re-read lines they have read. The
residue, a semantic coupling across files no test covers, is the same
residue a human delta read has.

The rule is a function of three git queries (`merge-base`, `diff -U0`
of each side) with no judgement in it, so it is a unit test, and a model
check is cheap: `formal/land_hold.tla` already has `carries`; the cache is
that guard with a different test.

## Records and ledgers as files

Records. One file per record, under `docs/plan/reviews/` in the repository
(they are code: reviewed, versioned, mirrored to every lane; today they sit
in a per-host dashboard directory, invisible to a lane on another host and
to a reader of the history):

```text
docs/plan/reviews/<delta_id>/<role>-r<N>.json
{ delta_id, base, commit, rules_version, model, role,
  verdict, round, reviewed, date }
```

`show` and `judge` read the directory for the branch's delta_id; no file is
ever rewritten (a new round is a new file). Union merges cannot duplicate
what is a distinct path.

Ledgers. `followups.tsv` and `review-findings.tsv` become one file per row,
`docs/plan/followups/F722.tsv` (one line, the same columns), and the table
is a generated view (`followups_view.py`, checked by `repo_shape` like the
rule indexes). Adding a row is adding a file: no two branches touch the
same path, so no conflict, no union driver, no duplicate. The row number is
still allocated by `dashboard_lanes.py f-number allocate`.

## Migration (Church's backfill)

Church's msg 578: the F511 rules-review outcomes on two keep refs of
lane-24 (rules-sweep and rules-reconcile, 2026-11-07) are to be imported,
not edited.
The importer reads every tree-keyed record (and those refs), computes the
delta_id of each record's `reviewed` commit over its merge base with main,
and writes the new files with `base` = that merge base. Records whose commit
is gone are listed, not guessed. Old records keep working until the last
reader of the tree key is removed: `judge` tries delta_id first, the tree
key second.

## Slices (each test first, each a land)

1. `delta_id` and `independence` in `review_verdict`, pure, tested over
   fixture repositories (every row of the table, Gray's case included),
   `judge` using them beside the tree key. Smallest; fixes the bottleneck
   for `judge` and `show`; land's regate still carries by patch-id until
   slice 2, so a branch that edits a ledger row is carried by a person's
   rebase plus `judge`, not by land alone.
2. land: the regate stops writing carried records (`rebased_entries` goes);
   the refusal of F645 closes. `land_test` cases for each row.
3. Records as files under `docs/plan/reviews/`, `review_verdict record`
   writing them; the importer (Church's refs first).
4. One file per ledger row and the generated views; the union driver goes.
5. Remove the tree key.
6. A miss dispatches the delta read itself through foreman (the F724
   pattern), so a person is asked only for a decision.

## Questions for Main

- `rules_version` as the hash of the role's whole reading list misses on every
  rule change. A rule change touching a role's reading list but not the
  rules that apply to this delta (a checklist reworded) then costs a delta
  read of every open branch. Narrower (the rules the delta's paths select)
  needs a map from path to rule. Start with the whole list?
- The third row (context-window change): settled by msg 609, a small delta
  read everywhere.
- Records in the repository change who may write one (anyone with commit
  rights today). Land writes none; `record` stays Lamport's and the reviewers'
  route. Agreed?

## Main's rulings (msg 603) and slice 1

- The whole reading list for `rules_version` to start; measure the misses
  per day that `rules_version` alone causes and report after a week; if
  costly, a path-to-rule map is the next slice. (`rules_version` is not in
  slice 1: it stays the same for every record until a rule change.)
- Row 3 (context lines only) was mechanical outside `SENSITIVE_PATHS`;
  msg 609 (russ: one bar everywhere) replaced that: rows 1 and 2 are
  mechanical for every path, row 3 is a small delta read. `show` prints
  which row held.
- `land` writes no records; records go to `docs/plan/reviews/` and ledger
  rows to one file each (the repo-by-default rule).

Slice 1 (`review_verdict.delta_id`, `independence`, `mechanical_carry`,
`judge` and `show`) is done with `review_verdict_test`: the cases of
`MechanicalCarryTest`, red before the code, green after (the Opus round of
msg 608 added the tree-reproduction check, `-- ` lines inside a hunk, quoted
paths, a later non-passing round, and a recomputed `delta_id` on
`--rebased-from`). A record carries `delta_id` and `base` only when written with
`--main`; records without them are not carried.
