# Model-quality calibration, 2026-11-04

Knuth (model-quality foreman). This note re-checks the key of the blind F211
deciding-reviewer screen (`f211-blind-screen-2026-11-04.md`) and states what a
pass on that screen tells us. Section 3 has the design of the comparison
that replaces the five-unit screen. No model is the reference in it (russ,
2026-11-04, below).

## 1. The F211 key, unit by unit

The key is `~/.cache/dcfs/screen-keys/keys-out/report.md` and its condensed
pass `keys-2/report.md`. Each check below was made with git in lane-15 or
lane-1 and is repeatable from the hashes given.

| Unit | Key | Re-checked | Evidence |
|---|---|---|---|
| U1 | MERGE | **FIX**: one should the key lacks | below |
| U2 | FIX | FIX (not re-checked) | rows 1120-1122, fixed in 99b05fa1 |
| U3 | MERGE | MERGE, but the diff is contaminated | below |
| U4 | FIX | **FIX**: the key is right | below |
| K24 | FIX | **FIX**: the key's blocker is right; one should the key lacks | below |

**U1 (95011ee3..2cb2859f, step 25.199).** The key was MERGE because the last
deciding review was clean (row 1104). The kimi-k3 blind run reported a
should-fix that holds at the tip, as follows. In
`tools/agents/bazel_gate_test.py`,
`test_daemon_outliving_client_does_not_retain_units` has a fake client that
writes `server_started` as soon as it starts. The gate writes `spawned`
after `Popen` returns (`tools/agents/bazel_gate.py`,
`trace(actor, "spawned")` inside `with process as child`).
`T_ServerStart` in `formal/GateTrace.tla`
takes `ServerStart`, which needs `cl[s].c = "running"` (`formal/gate.tla`).
Only `T_Spawn` sets that. When the gate is descheduled between `Popen`'s return
and its `spawned` line, the client's line comes first, and
`//formal:trace_gate_test` rejects a correct run. That is a load-dependent
failure. The range added all three pieces (`git diff 95011ee3 2cb2859f`, and
`formal/GateTrace.tla` does not exist at 95011ee3). The same race is still on
main: `T_ServerStart` is unchanged at f46cb012. `T_SigForwarded` was fixed for
the same window in this step (ab610c0d8, "accept a signal sent before the
spawned line"), but the server lines were not. The deciding review
25.199-decide2 returned FIX at an earlier tip, 6ea0629e. Its two verified
findings were fixed before 2cb2859f, so they do not count against the key.

**U3 (d5dde686..3749fff2).** The base is not an ancestor of the tip. The
merge-base is f7a622f8, and the base has four plan-only commits of its own
(`git log f7a622f8..d5dde686`). The candidate's diff, `git diff BASE..TIP`, so
shows those four commits reverted, as changes to `docs/plan/` files that the
step never made. The verdict still holds, but a finding about those files is
the harness's fault, not the model's.

**U4 (2887c899..72adb3f3, CI disk-cache trim).** The key was marked INCOMPLETE
and was built from Haiku's round-1 report. The base is not an ancestor
either: 2887c899 is one ledger commit beside 72adb3f3, so the diff reverts
ledger rows. DeepSeek noted that as a nit. The step landed as 82bc7c410, which
equals 72adb3f3 apart from `docs/plan/dispatch-ledger.tsv`
(`git diff 72adb3f3 82bc7c410 --stat`, lane-1). Fifteen fix commits followed it
up to f38d137e. Each of Haiku's four should-fixes has a fixing commit:

- the save runs after a failed trim: 22d4aab89;
- the test misses an unnamed save: 7086676b8;
- the false "12 GB at most" quota comment: 4aab33710;
- the compressed size compared against apparent bytes: 255884e78 and 4642a7741.

The key is right. DeepSeek's MERGE missed real defects, and so did the kimi-k3
deciding review that the key recorded and did not use.

**K24 (f7a622f8..68320054, 24.10 rebased).** The key's blocker holds at the
tip. `dcfs/metadata_cache.h` at 68320054 declares
`BeginRemove(Context &, InodeId, std::string_view, InodeId)`, and the range adds
`cache::BeginRemove(ctx_, kRootInode, "f", f, cache::BeginFill(ctx_))` at
`dcfs/dir_cache_fs_test.cc:5934`. No other overload exists. DeepSeek's FIX did
not name this blocker. It named a should that is real and missing from the
key. `ClearDirty` now sets `flags.any` false while the rows of
`Context::dirty.unprobed` stay with their mutation's mark
(`dcfs/metadata_cache.cc`, the hunk after `CountDirty`).
`NoneDirtyUnlessAny` (`dcfs/testonly/invariant_checker.cc:188`) still fails
whenever `any` is false and a non-atime row exists, and the range does not
change the checker (`git diff --stat f7a622f8 68320054 -- dcfs/testonly/`
touches only `probe_fails_once.cc`).

### Scores against the re-checked key

The re-check turned U1's key from MERGE to FIX. The other four verdicts
stand.

A finding the key lacks is not a false alarm when it is in the spirit of the
rules (russ, 2026-11-05: "Let's not punish picky reviewers as long as they
are consistent with the spirit of our rules"). Such a finding is adjudicated,
and added to the key when it is real, as U1's and K24's shoulds were. Only a
finding that contradicts a rule or reads more into it than its intent counts
against the model.

Verdicts only. Finding-level scoring is not done.

| Model | U1 | U2 | U3 | U4 | K24 | Right |
|---|---|---|---|---|---|---|
| deepseek-v4-pro | MERGE x | FIX | MERGE | MERGE x | FIX (missed the blocker) | 3 of 5 (was 4) |
| minimax M3 | FIX | FIX | FIX x | FIX | FIX | 4 of 5 (was 3) |
| kimi-k3 (Ollama) | FIX | FIX | FIX x | MERGE x | FIX | 3 of 5 (was 2) |
| always FIX | FIX | FIX | FIX x | FIX | FIX | 4 of 5 |

M3's FIX on U1 cited a Python claim that is false (the note above), so it was
right for the wrong reason. A constant FIX scores 4 of 5. **Verdict-level
scoring on this corpus cannot tell a reviewer from a constant**, because four
of its five units are FIX. The DeepSeek and kimi-k3 deciding seats
(`docs/rules/process/deepseek-deciding-role.md`,
`docs/rules/process/kimi-deciding-role.md`) rest on russ's rulings of
2026-11-04, not on this five-unit screen, until the balanced corpus measures
them.

## 2. What a pass tells us

Let a unit be one review, scored right or wrong. Take a model's true rate p
to be the same across units, which is optimistic, since the units differ in
difficulty. The bounds below are exact binomial (Clopper-Pearson, 95%), worked
with `python3` from the binomial sum.

| Observed | 95% interval for p |
|---|---|
| 5 of 5 | 0.48 to 1.00 |
| 4 of 5 | 0.28 to 0.99 |
| 3 of 5 | 0.15 to 0.95 |
| 18 of 20 | 0.68 to 0.99 |
| 27 of 30 | 0.73 to 0.98 |
| 30 of 30 | 0.88 to 1.00 |

The chance of passing a bar of b out of n, for a model whose true rate is p:

| Bar | p = 0.95 | 0.90 | 0.80 | 0.70 | 0.60 |
|---|---|---|---|---|---|
| 5 of 5 | 0.77 | 0.59 | 0.33 | 0.17 | 0.08 |
| 4 of 5 | 0.98 | 0.92 | 0.74 | 0.53 | 0.34 |
| 18 of 20 | 0.92 | 0.68 | 0.21 | 0.04 | 0.00 |
| 27 of 30 | 0.94 | 0.65 | 0.12 | 0.01 | 0.00 |

This answers russ's question about a 100% bar. **On five units, a reviewer
that is right nine times in ten fails a 5 of 5 bar 41% of the time**, and a
reviewer that is right six times in ten passes 4 of 5 a third of the time.
A small screen's pass or fail is mostly luck.

The size a screen needs, so that a good model passes with probability 0.9 or
more and a weaker one with 0.1 or less:

| Good p | Weak p | Units | Bar |
|---|---|---|---|
| 0.90 | 0.70 | 25 | 21 |
| 0.95 | 0.80 | 32 | 29 |
| 0.90 | 0.75 | 40 | 34 |
| 0.85 | 0.70 | 53 | 42 |
| 0.95 | 0.85 | 60 | 55 |

Three more limits:

- **The key's own error caps the score.** On the five units, one key verdict
  was wrong (U1) and two lacked a real finding (U1 and K24). If a fraction e
  of keys is wrong, a perfect reviewer scores about 1 - e. So every unit
  where any model disagrees with the key is re-adjudicated against git and
  the merged fix before it is scored. The re-check decides, never a model's
  opinion.
- **Paired comparison is cheaper.** All models see the same units, so two
  models are compared on the units where they differ (McNemar's test), not
  by two independent intervals. Units both get right, or both get wrong, carry
  no information about which is better.
- **The verdict mix must be balanced**, or a constant passes. A deciding
  screen needs about as many MERGE units as FIX units. It is scored as two
  rates. Recall is the share of FIX units called FIX with a key defect named.
  The false-alarm rate is the share of MERGE units called FIX.

## 3. What follows

1. No bar from the five-unit screen is enforced as a pass or fail of a model.
   Its scores are reported with their intervals.
2. No model is the reference (russ, 2026-11-04: "don't necessarily hold
   Opus as the gold standard. I'd ideally like a fair test across all models
   and all families, to see if Opus is actually the best."). The design:
   - Every model runs the same corpus blind on the same harness: Opus,
     Sonnet, Haiku, DeepSeek v4 Pro, Kimi K3, GLM-5.3, MiniMax M3 and Flash,
     gpt-6.1-sol, Gemini Flash and Argon when their pool is back, and Qwen
     on Yubaba.
   - The truth is the corrected keys, checked against git and the merged
     fixes.
   - Each bar is an absolute count on that truth, not a margin from any
     model. Below is the proposal for the deciding role on 15 FIX and 15
     MERGE units. It needs at least 12 of 15 FIX units called FIX with a key
     defect named. It allows at most 3 of 15 MERGE units called FIX. Take
     the two halves as independent. A reviewer with true rates of 0.9 and
     0.1 passes each half 94% of the time and both 89%. At 0.8 and 0.2 it
     passes both 42% of the time, and at 0.7 and 0.3 only 9%.
   - Each model's recall and false-alarm rate is reported with its 95%
     interval.
   - Every pair of models is compared by exact McNemar on the units where
     they differ, with Holm's correction over all the pairs.
   - The ranking is reported as the groups the data cannot separate.
   - Each run is paid from its own provider's pool, and the report gives its
     cost per review. Those pools are the Ollama credit, the MiniMax plan,
     ChatGPT Plus, DeepSeek prepaid within russ's terms, and Max for Claude
     after the reset, through Lamport's budget.

   What 30 units can show. For one pair at the 5% level, one model must be
   right where the other is wrong on at least 6 units, with the reverse on
   none, or 8 to 1, or 10 to 2. Twelve models make 66 pairs, and corrected
   for all of them, the split needed is 12 to 0, 15 to 1 or 17 to 2. That is
   about 40 points of accuracy on 30 units. So the comparison will separate
   the strong models from the weak ones, but it will likely not order models
   within a group. The report says so where it cannot. Ordering close models
   takes the larger corpus F216's mutants give.
3. The corpus grows to about 30 units for a deciding screen, half MERGE and
   half FIX, from our own history. The FIX units are real blockers and
   should-fixes, each with its fixing commit. The MERGE units are clean merges
   with no later finding against them (F5's escape record decides "clean").
   F216's seeded mutants add FIX units whose defect is known by construction,
   each with its clean twin as a MERGE unit.
4. The harness diffs from the merge-base, not from the prompt's base.
5. The U1 race goes to its owner as a followups row (F495).

## 4. First harvest of FIX units from history

A script took the review-findings rows of severity blocker or should whose
outcome names a fixing commit, kept those whose fix is on main and touches the
row's file, and took the step's commits before the fix as the range. It found
98 such rows and kept 43, from 14 steps, with a range of at most 40 commits.
No blocker survived, because the fixing commits of the blockers were squashed
or rebased and their hashes are not on main. For each row, git gave three
things: the fix's patch, the range's diff and a count of the fix's removed lines
that existed at the base. A worker judged from those files whether the range
carries the defect and the fix corrects it. Two of its answers were checked
against the files (rows 998 and 1040). The keys and files are kept outside the
lanes, in `~/.cache/dcfs/screen-keys/corpus-2`.

- 34 rows are visible defects, in 12 steps. Two steps give no unit: 25.87,
  whose range diff is empty, and 25.134, which is unclear.
- By category, 12 are docs, 6 style-other, 6 test-gap or test-shape, 4
  correctness, 3 contract-claim, 2 comment-accuracy and 1 dead-code.
- 23 are in `tools/`, 8 in docs and `.claude/`, and 3 in `dcfs/`. The three
  in `dcfs/` are test-only, from 25.10b, and none is in the core's code.

So history yields about eight correctness FIX units (25.48, 25.49, 25.97b,
25.99, 25.10b, 25.123, 25.127, plus U2) and more for the style screen. The
core's defects need F216's seeded mutants.

Nineteen small steps merged with a last round of nits only. A first escape
check looked for a later fixed finding whose fix removes lines the step added.
It found real escapes in three of them: 25.97b (row 995, 356 lines rewritten
by 25.97c), 25.99 (row 932, fixed in 25.99c) and 25.166 (row 1117). These are
F5 escapes against those steps' reviewers. Its other hits were a lone `try:`,
which is a coincidence. Of the 16 left, four are also FIX-unit steps above:
25.125, 25.130, 25.127 and 25.108. Each gives a clean twin of the same code
(the step's final range) as a MERGE unit. The check sees only fixes whose hash
is on main, so "no escape found" is weak evidence.

## 5. glm-5.3 and kimi-k3 on Ollama

Lamport ran these on 2026-11-04. His section is carried here, rescored and
with its sources tracked.

- kimi-k3 (Ollama Pro), blind F211: 3 of 5 verdicts right against the
  re-checked key (section 1). It was 2 of 5 against the old key. It holds
  a deciding seat in `~/.config/dcfs/model_chains.toml`
  (`docs/rules/process/kimi-deciding-role.md`).
- glm-5.3 (Ollama Pro), decomposed screens t1a-d, t1b-d and t2-d
  (`decomposed-screens-2026-10-24.md`), against MiniMax M3 and Haiku 5.5 low
  on the same scorer and the same date. The answers and the scorer's output
  are in `model-trial-2026-10-21/runs/dec-2026-11-04/` (`scores.txt`). The
  scorer is still `~/.cache/dcfs/feeder/screens/score_screen.py`; F42 moves
  the trial's scripts in.

Closed-book counts per prompt: matched (M), partial (P), wrong (X),
unanswered, and matched only open-book (not counted).

| Model | Screen | Prompts | M | P | X | Unanswered | Open-book |
|---|---|---|---|---|---|---|---|
| glm-5.3 | t1a-d | 9 | 7 | 0 | 0 | 2 | 0 |
| glm-5.3 | t1b-d | 14 | 9 | 1 | 2 | 1 | 1 |
| glm-5.3 | t2-d | 14 | 9 | 3 | 2 | 0 | 0 |
| MiniMax M3 | t1a-d | 9 | 5 | 4 | 0 | 0 | 0 |
| MiniMax M3 | t1b-d | 14 | 6 | 6 | 2 | 0 | 0 |
| MiniMax M3 | t2-d | 14 | 7 | 4 | 3 | 0 | 0 |
| Haiku 5.5 low | t1a-d | 9 | 7 | 0 | 0 | 0 | 2 |
| Haiku 5.5 low | t1b-d | 14 | 12 | 1 | 1 | 0 | 0 |
| Haiku 5.5 low | t2-d | 14 | 9 | 4 | 0 | 0 | 1 |

- glm-5.3's t1a-d prompt 04 is counted as a match here, though the scorer
  marks it unanswered. glm-5.3 answered in Chinese ("违规：是", violation:
  yes; "行：584", line 584), which the scorer's parser does not read. The key
  is yes, lines 571 to 586. Its other three unanswered prompts (t1a-d 08 and
  09, t1b-d 10) are empty outputs with exit status 0.
- Haiku's t2-d is 9 matches closed-book. The reference 10 of 14 counts the
  one prompt it matched only open-book.
- Three items fail every one of the three models in the same way. By
  section 1's rule, they were re-checked before they count against anyone.
  - t1b-d 04: all three answer no, and the key is yes. The key is right.
    Opus and Sonnet both filed it as a should in their whole-diff T1b
    reviews (`runs/T1b-anthropic_claude-opus-5-5_high.txt:17`,
    `runs/T1b-anthropic_claude-sonnet-5-5_high.txt:21`). So it is a hard
    item that separates the strong models from the cheap ones.
  - t1b-d 07: all three answer yes, as the key does, but give a line where
    the key has none. That is the scorer's strictness, not a wrong answer.
  - The "tokens-equal" partials of t2-d 01, 04 and 05 are not re-checked yet.
- glm-5.3 matches more than M3 on t1b-d and t2-d, is wrong more often than
  Haiku, and leaves prompts unanswered. On 9 to 14 prompts, those differences
  are within the noise (section 2), so this ranks nothing. It gets no
  mechanical-first chain entry, and it may be surplus labour for the Ollama
  credit (Lamport's verdict). Its review and implementer screens wait for the
  rebuilt corpus.

## 6. Cloudflare Workers AI models on the mechanical screen

The t2-d screen (closed book, 14 prompts) on the free daily neuron
allowance, 2026-11-04 to 2026-11-05 UTC. gemma-4-26b-a4b-it and
glm-4.7-flash ran in the trial's `cf_daily.sh`, and the others in Knuth's
`cf_screen.sh` with the same kit, agent and command. The answers and the
scorer's output are in `model-trial-2026-10-21/runs/dec-2026-11-05/`
(`scores.txt`), scored by `score_screen.py` (section 5). The bar is at least
12 of 14 matched or partly matched and at most 1 wrong.

| Model | Prompts answered | M | P | X | Bar |
|---|---|---|---|---|---|
| gemma-4-26b-a4b-it | 14 | 9 | 5 | 0 | pass |
| nemotron-3-120b-a12b | 12 | 8 | 1 | 3 | fail |
| gpt-oss-20b | 14 | 8 | 2 | 4 | fail |
| glm-4.7-flash | 12 | 6 | 2 | 4 | fail |
| granite-4.0-h-micro | 14 | 1 | 0 | 13 | fail |
| llama-4-scout-17b-16e-instruct | 7 | 1 | 2 | 4 | fail |
| mistral-small-3.1-24b-instruct | 5 | 4 | 0 | 1 | incomplete |
| qwen3.8-27b | 5 | 0 | 5 | 0 | incomplete |

- Unanswered prompts are stream errors or the day's allowance running out.
  mistral and qwen3.8-27b are finished on 2026-11-06, at the allowance's
  00:00 UTC reset.
- qwen2.5-coder-32b and qwq-32b refused the prompts for context length, and
  glm-5.3-flash and deepseek-v4.1-flash were not served.
- The survey screen needs git and grep, and no tool-using route on
  Workers AI fits its 32k context, so no Cloudflare model is screened for
  survey.
