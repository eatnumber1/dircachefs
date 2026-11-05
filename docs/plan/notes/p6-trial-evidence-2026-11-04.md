# P6 trial evidence packet, 2026-11-04

For russ's decision on followups.tsv row F297, exit condition 3: "russ
decides, after a narrow trial in one lane". The trial was approved by russ
on 2026-10-31; the moratorium and its reason are row F297's. Sources, and
only these: [S1 evidence](p6-s1-evidence-2026-11-01.md),
[S4 evidence](p6-s4-evidence-2026-11-04.md),
[S5 evidence](p6-s5-evidence-2026-11-04.md),
[S7 evidence](p6-s7-evidence-2026-11-02.md), the
[btime design note](btime-design-2026-11-02.md), and the followups.tsv rows
named below. Facts that live only in the orchestrator log say so; what no
source records says "not recorded".

## 0. Summary

- Merged in the trial window: the rename test work -- S1 (model + trace),
  S3a (unit errno cases), S3b (differential oracle), S4 (T1 shapes), S5 (T2
  observer), S7 (two-directory model) -- and the btime groundwork: the
  design note, S0a (identity model), S0b (trace spec), S6 (divergence
  records). The first product-code slice, F332 S1 (`KnownBtime` and
  `BtimesAgree`, no caller changed), merged last (`bcb5c3f85`).
- The trial merged no product fix: every merged slice is tests, model or
  docs; the design note's fix slices (S4, S2, S7, and S5 at step 25.40) are
  all still open.
- Never red on main: every breakage recorded in section 4 stayed inside the
  lane. Main went red once in the window (2026-11-03) and not from a trial
  slice; whose change caused it is not recorded here.
- Not proven: every guest run went through the one shell that has
  `/dev/kvm` (section 2); the Whiteout case is skipped by ruling
  (followups.tsv row F321); no test reaches `Rename`'s `same_inode` branch;
  18 of S1's and 55 of S7's mutation survivors are open; row F134's silent
  error drop is untested; the btime schema migration (F332 S4) has not
  started.
- The one SLIP, 2026-11-01: step-TA2, a docs step outside the trial slices,
  merged while its presubmit had one failure (the row F318 timeout),
  because a chained command merged without gating on the return code. The
  test rerun alone on the merged tree passed; since then a merge is one
  background command gated on rc, later tools/agents:land.
- Whether to widen or end the trial is russ's call (row F297); this packet
  makes no recommendation.

## 1. Slices merged

| Slice | Tip | Test-first evidence | Reviews and verdicts | Mutation / coverage | Rework |
|---|---|---|---|---|---|
| S1 rename atomicity model + trace (24 commits) | `2573f7474` | the two EAGAIN cells `unlink_reply_eagain` and `rename_reply_eagain` red first ([S1 evidence](p6-s1-evidence-2026-11-01.md) sec 2) | glm-5.3-flash round 1 (gaps: TLC violation text not kept, no mutation run); Sonnet fix round added the run (27 mutants never ran, 22 open, 20 invalid, two hole cells); Opus deciding (after agy Opus hit its quota): fix first, evidence and docs only; one fix done by the orchestrator after a free worker hit HTTP 429 | 27 survivors at the last outcome: 9 equivalent (`tools/mutation/equivalent.txt`), 18 open with reasons (note sec 3.5) | the fix round itself; the first land chain's presubmit passed (1023 tests), main moved, the branch was rebased and landed |
| S3a T4 unit errno cases (`dir_cache_fs_test`) | `1162a8c0e` | red evidence for the missing-src and reresolve cases; no evidence note in docs/plan/notes/ | nvidia deepseek review failed (transport timeout); second review glm-5.3-flash; row F134 stayed open | coverage 93.04 -> 96.52 lines (the orchestrator's run, recorded in the orchestrator log) | the orchestrator strengthened the zero-reads check; the worker ran on a free route (yubaba/qwen after an nvidia 429 and the opencode free-limit) |
| S3b errno oracle vs a twin tree (ext4/xfs/btrfs) | `eaf0b839c` | red shown on ext4, xfs and btrfs | agy gemini flash: 6 findings, fixed | no mutation run recorded | the 6 findings; the WHITEOUT case is a documented skip (followups.tsv row F321) |
| S4 T1 shapes, 16 cases | `c31cdb219` | [S4 evidence](p6-s4-evidence-2026-11-04.md); no red-first run of the tests on unchanged code is recorded there | three style review rounds (optional_ref, a misquoted S3b comment, unverifiable sector figures) | SetNegative removed from `Rename`'s non-exchange branch: killed on all 3 filesystems; `exchange \|\| same_inode` reduced to `same_inode`: killed on all 3; `same_inode` forced false: NOT killed, the kernel answers two links of one inode itself and never sends the request to FUSE; no unit test calling `Rename` directly was added; finding F487 | the tests failed on the first guest runs (Remember on ELOOP; xfs/btrfs extra reads), fixed by the orchestrator; the worker had no green run (commit `7715f3ad6`, section 2) |
| S5 T2 observer (`rename_observer_test{,_xfs,_btrfs}`) | `d91e16c3a` | [S5 evidence](p6-s5-evidence-2026-11-04.md); the native twin runs first as the fixture check | four Sonnet style rounds (hand-copied RENAME_EXCHANGE, matcher misuse, process-history comments, an unverifiable kernel citation removed); Ollama deepseek-v4-pro deciding: MERGE with two nits (EXPECT_THAT from worker threads, a stale comment), recorded as follow-ups, not folded | `exchange \|\| same_inode` reduced to `same_inode`: all three fail with the observer's ENOENT on `b` while the native twin passes | the first native btrfs run failed (readdir races a rename); the listing check moved after the writer |
| S7 two-directory rename model (formal only, no product code) | `5253c0aa5` | 8 known-bug cells red first ([S7 evidence](p6-s7-evidence-2026-11-02.md) sec 2) | Opus deciding: no HIGH, 3 medium, 3 low, 2 nit, fixed by a Sonnet fix round (3 commits); seven style rounds (free routes hit 429s, so Sonnet ran them; the findings were nits, recorded as row F497) | 276 mutants of the changed functions: 191 killed, 55 open, 23 equivalent, 2 suppressed, 5 invalid; 8 cells, 10 premises, 6 configurations; 45,798 s (note sec 4/6) | the first land attempts failed: a rebase collision of follow-up row ids, and spec_check (a constant used as an operator on main, fixed in `d9a38c625`); follow-up row F475 (R13 across directories) |
| F332 btime design note | `2d2fa21b0` | n/a (a design note; [btime design](btime-design-2026-11-02.md)) | two Opus reviews (4 HIGH + 11 med/low, then 2 HIGH + 1 med + 5 low), every finding disposed in appendix A | n/a | revised after each review; carries Main's rulings (R1-R7, then R8-R10 on its questions) |
| F332 S0a btime identity model (`formal/ident.tla`, every case's known-bug cell) | `c8d895e56` | every case's cell ran and fails as named ([btime design](btime-design-2026-11-02.md) sec 5; S0a ran them) | Opus deciding MERGE with 3 LOW (the C8 doc fix and follow-up F486 done); style review MERGE | every configuration's distinct-state count before and after recorded (appendix; `MC_ident_stubs` 217,366 -> 1,362,097) | state counts grew in every existing configuration; `ident_power_oob_test` and `ident_stubs_test` re-classed (appendix) |
| F332 S0b IdentTrace refresh line, `rowBt`, two synthetic traces | `5b0a94b27` | shows no case by design: "It shows no case: C8 has no trace evidence" ([btime design](btime-design-2026-11-02.md) sec 6, S0b) | Opus review MERGE; style FIX (3 low) then MERGE | n/a | none recorded |
| F332 S6 btime divergences in the behave-like-backing rule file and the questions table | `a652b3045` | n/a (docs) | two Sonnet style rounds (first FIX: kernel citation form, a ragged line, list merging) | n/a | the first round's findings |
| F332 S1 `KnownBtime` and `BtimesAgree`, no caller changed | `bcb5c3f85` | red first: commit `169de4aac` (stubs and tests) fails 5 tests in the guest, run by the orchestrator; green at the tip | style MERGE (round 2, after a by-value optional fix); DeepSeek deciding MERGE; Sonnet correctness MERGE | n/a (two pure helpers) | three land attempts failed before the fourth: the F318 flake (followups.tsv row F318), then main moving during the 15-minute presubmit, twice (a rebase and a carried verdict each time) |

S3a and S3b have no evidence notes under docs/plan/notes/; their cells above
carry what the record keeps.

## 2. The KVM blocker

The trial's tests run only in QEMU guests, and the worker sandboxes have no
`/dev/kvm`. What that meant, with each statement's record:

- What ran without KVM: nothing. The trial's tests run only in QEMU
  guests, and every recorded run of them went through the orchestrator's
  shell, which has `/dev/kvm`; the orchestrator ran every guest test and
  mutation of S4 and S5, and the S1 fix. The S4 evidence note's Runs
  section says "All with `/dev/kvm`", through tools/agents/bazel_gate.py,
  on ext4, xfs and btrfs ([S4 evidence](p6-s4-evidence-2026-11-04.md)). The
  [S5 evidence](p6-s5-evidence-2026-11-04.md) Runs section says "With
  `/dev/kvm`, on ext4, xfs and btrfs". The S4 note's red-run logs were
  kept as untracked scratch in the lane's `.review/`; its table is their
  record.
- What the worker could do: write and build. The S4 worker ran its
  SetNegative mutation under TCG and all three filesystems timed out. Its
  commit `7715f3ad6` ("plan: P6-S4: record mutation evidence and the KVM
  blocker") says: "all three filesystems timed out under TCG; no /dev/kvm
  exists here" and "No green run exists"; the message names its own
  test-time capture (`.review/p6-s4-red-negative.log`).
- What was skipped: one test only, `RenameDiffOpenDivergenceTest.Whiteout`
  (GTEST_SKIP) -- followups.tsv row F321: dcfs answers RENAME_WHITEOUT with
  EINVAL where the backing renames; russ ruled 2026-10-31 that it is a bug,
  and fix slice W is not done.
- What it means: the orchestrator's shell is the only place guest tests
  run; a worker can write and build but cannot run the suite, so a slice's
  green evidence exists only where someone with KVM captured it at test
  time.

## 3. What remains

P6 slices not done in the trial:

- S6, the crash cases (T3): no risk recorded.
- W, the whiteout fix (followups.tsv row F321): model first, then an
  overlayfs guest; the risk is a new rename flag path in dcfs and a new
  guest filesystem; done when xfstests generic/078 runs instead of notrun.
- E, ENOSPC/EDQUOT and a full cache database during a rename (followups.tsv
  row F330): model cell first, then a differential guest test; the risk is
  that both errno rows are unverified (the design note's Appendix A rows
  ENOSPC and EDQUOT).

F332 fix slices ([btime design](btime-design-2026-11-02.md) sec 6), none
started:

- S4, schema v7 NULL btime: a migration of persistent rows; it needs an
  Opus deciding review, and no Opus seat is free until Max reopens
  2026-11-06T08Z (the orchestrator log, not a repo source).
- S2, writers and comparisons use only reported btimes (~25 cases): the
  riskiest of the fix slices.
- S7, the root check compares btime; and serve btime at step 25.40: no risk
  recorded.

Open followups.tsv rows:

- F134: `ReresolveAfterFailure` drops every non-EINTR error of
  `LookupOrPopulate` silently; untested.
- F326: formal/README.md's "KernelDirLock is TRUE" note must be marked
  temporary.
- F318: `//tools/diff_coverage:no_input_dir_test` hits its 60 s timeout in
  a cold presubmit under load; the row's rule: a gate that answers late,
  not wrongly.
- F333: FUSE over io_uring, an open design choice, to be decided in the
  io_uring phase's design note.
- F486: shrink `MC_ident_stubs` (1,362,097 distinct states, 6.3x since the
  btime cells).
- F487: after a failed directory rename (ENOTEMPTY) on xfs and btrfs, dcfs
  reads the backing disk if the names were stat-ed after their listing;
  found by S4 ([S4 evidence](p6-s4-evidence-2026-11-04.md)).
- F475: model R13 across directories; E's listing is never complete
  ([S7 evidence](p6-s7-evidence-2026-11-02.md) sec 7).
- F497: the S7 and S0a comment nits (about 126 step tags in comments,
  line-number cites, dated figures).

## 4. Trust problems

The moratorium's reason is trust (row F297, russ 2026-10-29: "I imposed it
because you broke some trust through repeated breakages and then repeated
nearsighted attempts to fix it."). Everything below happened in the trial
window and stayed out of main; each item says whether it recurred.

- The SLIP, 2026-11-01 (the one): step-TA2, a docs step and not a trial
  slice, merged although its presubmit had one failure (the F318 timeout),
  because a chained command merged without gating on the return code.
  Reported to Main; the test rerun alone on the merged tree passed. No
  second slip is recorded.
- The F318 flake: `//tools/diff_coverage:no_input_dir_test` TIMEOUT 60 s in
  cold presubmits under load; seen at the S3, step-TA and step-TA2 gates,
  in the step-F332 gate (2026-11-02) and again in the F332 S1 land
  (followups.tsv row F318). Recurred: yes, at five recorded points.
- A stale Reviewed-By trailer on an older commit made a land fail;
  stripped with the tree unchanged. No recurrence recorded.
- After a rebase, two stray follow-up rows (F464/F465) were re-added;
  deleted. No recurrence recorded.
- A sed across followups.tsv hit another foreman's row; restored with
  git checkout. No recurrence recorded.
- An accidental broad `bazel run //formal:all` was stopped. No recurrence
  recorded.
- A worker run on Max (S4g) was wasted because workers lack `/dev/kvm`
  (section 2). No recurrence recorded.
- Free routes failed many times (nvidia 429s and transport timeouts, the
  opencode free-limit, agy Opus quota); the next route ran each time, and
  no commit was lost. Recurred: repeatedly, in S1, S3a and S7.
- Workers stopped on their own Bash denials twice (S1, S7) and were
  resumed; the denials were not worked around. Recurred: the two recorded
  times.
- Main red once, not from a trial slice: the orchestrator log for
  2026-11-03 records that Main froze all lands because main `e48894b0` was
  red (an `nfs_backing_test` kernel oops under coverage) and lifted the
  freeze at `17a73597`; the trial's S7 land waited. Whose change caused it:
  not recorded here.

Stated plainly, as row F297's reason asks: in this window no merge broke
main and no fix hid a problem; the SLIP above is a merge on a red presubmit
in the same window, a docs step.
