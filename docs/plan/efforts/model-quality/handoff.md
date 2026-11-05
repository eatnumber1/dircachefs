# model-quality handoff

Owner: Knuth.

Snapshot imported for cold boot on 2026-11-04. Historical
instructions below yield to the current effort index and
repository rules. Local runtime files remain a cache.

# Knuth (foreman-13) handoff

Lane: lanes/lane-15, branch knuth-model-quality. Effort index
docs/plan/efforts/model-quality/AGENTS.md.

## 2026-11-04 state
- Commit 38029398e: effort index, efforts README row, note
docs/plan/notes/model-quality-calibration-2026-11-04.md,
  rows F495 (Hopper: GateTrace server_started race) and F496 (the owner's: key +
harness fixes); took over F5 F6 F158 F211 F216.
- Not yet landed: needs fast //tools/... green, a style review and a correctness
review recorded (review_verdict), then land.py
  from a gate checkout lanes/lane-15.gate (not made yet).
- Key re-check results: U1 key wrong (should be FIX; kimi's should #1 is real),
U4 key right (four fixing commits),
  K24 blocker right + DeepSeek's NoneDirtyUnlessAny should real; U3/U4 bases not
ancestors (diff from merge-base).
- Rescored verdicts: DeepSeek 3/5, M3 4/5, kimi 3/5, always-FIX 4/5.
- Next: Opus/Sonnet controls need Max slots from Lamport (held to
2026-11-06T08:00Z). Fix runner to merge-base.
  Corpus growth (C3) via free workers: the owner's review-findings.tsv for
blockers with fixing commits + clean merges.
- Report to Main after the note lands (stats + DeepSeek rule's evidence).
- Sent: Lamport (results, Max slot request), Hopper (F495), Main (calibration
report).
- Running: style review yubaba -> $LOCAL_CACHE/foreman-13/style-r1; fast
//tools/... -> lane .review/knuth-fast.log;
  Sol corpus verify (F158) -> $LOCAL_CACHE/foreman-13/corpus-verify (candidates
.review/knuth/fix-units.tsv, 43 rows/14 steps,
  from corpus/the owner's.py). Note: opencode read-only may have no shell; if
Sol can't run git, extract diffs as files.
- Land needs gate checkout lanes/lane-15.gate (worktree at origin/main) + style
verdict recorded.
- c74cba28a: wrap fixes; fast //tools/... 149/149 pass at c74cba28a.
- Sol pass 1 useless (no shell). Evidence files now in lane
.review/knuth/rows/row-N.txt (corpus/extract.py);
  Sol pass 2 -> $LOCAL_CACHE/foreman-13/corpus-verify2. Mechanical: 26.17c
preexisting, 25.87 empty range diff.
- MERGE candidates: corpus/merge-candidates.tsv (corpus/clean.py; last round
nit-only); 19 small ones.
  Twins: 25.97b 25.99 25.125 25.130 25.127 25.108 25.134 have both a FIX unit
(base..fix^) and a MERGE (base..final).
  Still to do for MERGE: escape check (F5) that no later commit fixed a defect
in them.
- Lamport msg 2: Max controls granted 2026-11-06T08:00Z..11-08T08:00Z, one at a
time, stop at 30% Claude week,
  tell him the first run. Asked him for a second, clean lane (empty .review).
Sent him specs for fixes 1, 2, 4.
  Runner ready: $LOCAL_CACHE/foreman-13/blind.sh LANE ENTRY TAG [UNITS]
(merge-base diffs, outside-lane audit).
  Entries: max/claude-opus-5-5#high, max/claude-sonnet-5-5#high. Ollama free
through Lamport (3 concurrent).
- the owner's note must also correct Lamport's F211 note (kimi 2/5 -> 3/5 etc.),
once his lands.
- Lamport msg 4: blind lane = lanes/lane-11 (branch blind-runs). Fetched
72adb3f3 into it from lane-1 (unreferenced object).
  Runner dry-run on U3 (nvidia glm flash) killed at once: another foreman's
NVIDIA job was running (F161: one at a time).
  Runner now refuses NVIDIA when one runs, restores lane branch, removes
.screen. Prompt construction checked.
[Sensitive or blind-key reference omitted.]
  ~8 correctness FIX units (25.48 25.49 25.97b 25.99 25.10b 25.123 25.127 + U2);
core defects need F216 mutants.
  Note section 4 added: 4bea9494c. Slice table C3 state still says queued:
update with review fixes.
- Next while waiting: F5 escape check of MERGE candidates; F216 mutant design
(C++ core units).
- Escape check 1 (corpus/escapes.py; corpus-2/escape-check-1.txt): candidate
escapes in 25.97b (row 995, 356 lines: real),
  25.99 (932; MS-guard 1452-1455 1-line), 25.127 (MS-guard 1-line), 25.166 (1117
1-line). 1-line hits may be coincidence:
  inspect. 15 MERGE candidates with no escape found (weak: only fixes whose hash
is on main are seen). Feeds C5/F5 too.
  Inspected: 1452-1455 hits are the line try: (coincidence) -> 25.127 clean so
far. Real escapes: 25.97b (row 995),
  25.99 (row 932, 25.99c), 25.166 (row 1117). Exclude those 3 from MERGE units;
they are F5 escape records.
  Usable MERGE candidates now 16 (incl. twins 25.125 25.130 25.127 25.108
25.134). escapes.py should skip trivial lines.
- Lamport msg 6: carried his kimi/glm section as note section 5 (6eba28b97);
answers+scores in
  docs/plan/notes/model-trial-2026-10-21/runs/dec-2026-11-04/. glm t1a-d 04 =
match (Chinese answer; scorer bug).
  TODO: re-check key items t1b-d 04, t1b-d 07, t2-d 01/04/05 (all three models
fail identically).
  Slice table needs updating (C3 running, C5 started) in the review-fix commit.
- 73c01a238: t1b-d 04 key RIGHT (Opus+Sonnet flagged K4 in T1b whole-diff runs):
hard discriminating item, keep.
  t1b-d 07: scorer strictness (verdict right, key line '-'). t2-d tokens-equal
partials not re-checked.
  fast //tools/... 149/149 at 6eba28b97. Style r1 (yubaba, old tree 38029398e)
still running; then r2 on HEAD.
- russ via Main msg 7: NO reference model. All models blind on same corpus;
absolute bars on git-checked keys;
  pairwise exact McNemar + Holm; rank groups with intervals; cost per review;
each provider's pool. Noted: a944ed4f8.
  Told Lamport: no 5-unit controls; Claude runs on 30-unit corpus later, fresh
request then.
  Corpus status: FIX = U1 U2 U4 K24 + ~8 correctness harvest = ~12; need ~3+
more -> F216 mutants (core C++).
  MERGE = U3 + 16 candidates. Proposal bar: >=12/15 recall, <=3/15 false alarms.
  No reply to Main needed until results.
- F216 bases: corpus/survival.py -> corpus-2/core-survival.tsv: 98 core steps
(20-400 added core lines);
  ~25 with >=90% of added lines still on main (12.5 24.5 25.10b 25.28b 25.58
25.72x3 25.73 8.5 22.5 24.4 25.23 ...).
  Next F216 design: per base, one mutant (dropped check / inverted condition /
missed error path / lost fsync /
  reorder) as an extra commit on the step tip; the clean twin is the step itself
(MERGE, by survival).
  Validate each mutant: compiles at that tip, and the defect is a documented
invariant breach (cite design.md).
  Mutant generation is labour -> free worker with exact operator spec; the owner
pick sites and verify.
- URGENT for Lamport (msg 8): land the note, then message him the merge commit
(his kimi-seat rule cites it).
  a719e36ad adds the one-clause key-correction sentence. Gate worktree made:
lanes/lane-15.gate.
  Main moved 5 commits: after style review, rebase, review_verdict record (+
--rebased-from), then land.py.
- Style r1 MERGE recorded (a944ed4f, qwen3.8-27b) + carried; nit fixed
5d8df0122; ledger r1 rows committed; style r2 (yubaba)
  MERGE with nit (empty body; fixed by amend, same tree). r2 nit NOT yet in
review-findings.tsv: record on next branch as fixed.
- land attempt 1: not ancestor; attempt 2: presubmit ok (22 min) but check
refused (main moved: not fast-forward).
  Attempt 3 running -> $LOCAL_CACHE/foreman-13/land3.log. After merge: message
Lamport the merge commit.
[Sensitive or blind-key reference omitted.]
  m4 25.72); bases escape-checked clean. Next: blind second-read via free worker
(prompt foreman-13/mutant-verify.prompt.md,
  evidence foreman-13/mutant-evidence/ -> copy into lane
.review/knuth/mutant-evidence after land), then compile check.
- LANDED: a652b304..d928805d (calibration note on main). Lamport told.
- Branch knuth-model-quality-2 (lane-15): d45852db7 r2 ledger row + landed
hashes in r1 outcomes; 8492fdfef slice table.
  Not landed yet (needs style review; batch with later work).
[Sensitive or blind-key reference omitted.]
[Sensitive or blind-key reference omitted.]
  (37 finding rows, all 16 FIX units). FIX tips = earliest pre-fix tip with most
VISIBLE rows. prompt-template.md.
- Runner: foreman-13/blind2.sh LANE ENTRY TAG [ids]; mutant via commit-tree
(same parent/author/message), tested.
- Asked Lamport (C2): routes for every family + 2 more blind lanes + Max 96
reviews from 11-06T08:00Z. Await reply.
- score2.py (foreman-13/corpus): verdict scoring, CP intervals, exact McNemar +
Holm; synthetic test ok (always-FIX fails bar).
  Bar on 16+16: >=13/16 caught, <=3/16 flagged: pass 87% at .9/.1, 36% at .8/.2,
6% at .7/.3.
- blind2.sh audit now also lists in-lane reads of review-findings.tsv / notes /
ledgers (records-read.txt).
- F5 escapes (for the C2 note): 25.97b->row 995 (passed by Haiku foreman-review
+ Sonnet style r2);
  25.99->row 932 (Haiku + Sonnet style r3); 25.166->row 1117 (deciding Haiku-low
r5). All should-level.
