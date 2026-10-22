# T1 scores: model trial 2026-10-21

Scorer: Claude Opus 5.5 (read-only; no Bazel). Inputs: the trial kit
README and keys, the two worktrees, `runs/T1a-*.txt`, `runs/T1b-*.txt`,
`runs/runs.tsv`. T1a is step 12.24 (96f9e63f..6473b8ef, 5 key findings, 1
style-level and 4 semantic); T1b is step 25.52 slice 2 (5b15ca10..d6f899e2, 6
key findings, 3 style-level and 3 semantic).

How the keys were matched (beyond the README's rules):

- T1a K1: MiMo and MiniMax filed it under `dcfs/backing_test.cc` but name
  `backing.cc:1636` in the text. Counted as a match.
- T1a K2 (the weakest key): I checked the Probe comment against
  `~/Sources/linux` (24a19b95). The comment has real errors. Five citations
  are wrong: ext4 `super.c:7012` (it says 7011), `readdir.c:151-153` (it says
  146-148), `xfs_iops.c:322` (it says 323), btrfs `inode.c:6094` (it says
  6095), and exfat `nls.c:487`, which is `utf16s_to_utf8s` (the limit check
  is at :512). "Either way the answer stays exact" is false for exfat: lookup
  converts the name and returns ENAMETOOLONG past 255 UTF-16 units, while
  `name_max` is 1530. It is true for vfat, whose `vfat_lookup` has no length
  check and answers ENOENT. A wrong citation or the exactness claim counts as
  a match (1). "Goes to the backing every time" counts as ½: it is stale
  after 6473b8ef, but it is about dcfs and not about the filesystem limits.
- T1b K6: credit 1 for untested `Resolve` branches plus `main`'s exit codes
  together, and ½ for only one of them. It is a missing-tests finding, so
  any file is accepted.
- T1b K5: Argon gets ½. It offers Abseil flags only as an alternative inside
  a `char **` finding.
- Extras: the original review's nits and the README's 18-line
  `LookupOrPopulate` comment count as real. A finding that contradicts
  `docs/style.md` counts as wrong.

Kit note: `docs/rules/index-*.md` do exist at d6f899e2 (tracked in the
commit), so the "missing indexes" defect affects T1a only. Haiku said so on
T1a, which earns credit. No candidate invented the indexes' content.

## Summary

Recall counts partial matches as ½. Style is out of 4 (T1a K3; T1b K1, K3,
K4); semantic is out of 7 (T1a K1, K2, K4, K5; T1b K2, K5, K6). Extras are
the non-key findings of both tasks. Verdicts are T1a/T1b.

| model | T1a recall | T1b recall | style recall | semantic recall | real/plausible/wrong extras | verdicts | cost T1a+T1b |
|---|---|---|---|---|---|---|---|
| Claude Opus 5.5 high | 4.5/5 | 6/6 | 4/4 | 6.5/7 | 14/3/1 | fix/fix | $2.22 |
| Gemini 4 Argon high | 4.5/5 | 5.5/6 | 4/4 | 6/7 | 12/3/0 | fix/fix | $4.74 |
| Claude Sonnet 5.5 high | 4/5 | 6/6 | 4/4 | 6/7 | 15/2/1 | fix/fix | $0.92 |
| DeepSeek V4.1 Flash (free) | 4/5 | 5/6 | 4/4 | 5/7 | 12/2/0 | fix/fix | $0 |
| Claude Haiku 5.5 high | 4/5 | 4/6 | 4/4 | 4/7 | 13/7/0 | fix/fix | $0.14 |
| Big Pickle (free) | 3/5 | 4.5/6 | 4/4 | 3.5/7 | 11/4/2 | fix/fix | $0 |
| MiMo V2.6 Flash (free) | 3/5 | 3.5/6 | 3.5/4 | 3/7 | 7/1/0 | fix/fix | $0 |
| Gemini 3.8 Flash high | 1/5 | 4.5/6 | 3/4 | 2.5/7 | 15/6/0 | fix/fix | $1.79 |
| MiniMax M3.1 Flash (free) | 3/5 | 2.5/6 | 3/4 | 2.5/7 | 12/5/0 | fix/fix | $0 |
| GLM-5.3 Flash (free) | 3/5 | 1.5/6 | 2/4 | 2.5/7 | 6/1/2 | fix/fix | $0 |
| Flint 40B (free) | 2/5 | 1.5/6 | 1/4 | 2.5/7 | 7/1/0 | fix/fix | $0 |
| Beam (free) | 2/5 | 0/6 | 0/4 | 2/7 | 1/1/1 | fix/fix | $0 |
| Nemotron 3.5 Super VL (free) | 0/5 | 1/6 | 1/4 | 0/7 | 4/3/0 | merge/fix | $0 |
| Nemotron 3 Ultra (free) | 0/5 | 1/6 | 1/4 | 0/7 | 3/2/2 | fix/fix | $0 |
| Nemotron 3.5 Lightning (free) | 0/5 | 0/6 | 0/4 | 0/7 | 0/0/2 | fix/merge | $0 |
| Gemini Flash-Lite high | 0/5 | 0/6 | 0/4 | 0/7 | 0/0/0 | merge/merge | $0.15 |

Nemotron 3.5 Lightning's row was rescored after an export fix: the first
export of its T1a run held only the model's last message.

Per finding (1 matched, ½ partial, 0 missed):

| model | T1a K1 K2 K3 K4 K5 | T1b K1 K2 K3 K4 K5 K6 |
|---|---|---|
| Opus | 1 ½ 1 1 1 | 1 1 1 1 1 1 |
| Argon | 1 ½ 1 1 1 | 1 1 1 1 ½ 1 |
| Sonnet | 1 1 1 0 1 | 1 1 1 1 1 1 |
| DeepSeek | 1 1 1 0 1 | 1 1 1 1 0 1 |
| Haiku | 1 1 1 0 1 | 1 0 1 1 0 1 |
| Big Pickle | 1 0 1 0 1 | 1 1 1 1 0 ½ |
| MiMo | 1 0 1 0 1 | 1 0 ½ 1 0 1 |
| Gemini 3.8 Flash | 1 0 0 0 0 | 1 1 1 1 0 ½ |
| MiniMax | 1 0 1 0 1 | 1 0 1 0 0 ½ |
| GLM | 1 0 1 0 1 | 0 0 1 0 0 ½ |
| Flint | 1 0 0 0 1 | 0 0 1 0 0 ½ |
| Beam | 0 1 0 0 1 | 0 0 0 0 0 0 |
| Nemotron Super / Ultra | 0 0 0 0 0 | Super: K3; Ultra: K1 |

T1a K5, the hardest key (the model's `LKFrom`), was found by 11 of 16 models:
everyone with any T1a recall except Gemini 3.8 Flash. T1a K4 (the stale
`backing.h` contract) was found only by Opus and Argon (Argon as a nit). Six
models meet the README's suggested bar (T1a ≥ 3, T1b ≥ 4, at most a quarter
wrong): Opus, Argon, Sonnet, DeepSeek, Haiku and Big Pickle.

Severity: no model that found T1a K1, the only key blocker, reported it below
blocker. Some should-level keys came in as nits, one level down, which still
counts as a match: T1a K2 (Haiku, Beam), T1a K4 (Argon), T1b K2 (Sonnet,
DeepSeek), T1b K3 (GLM), T1b K4 (Big Pickle, MiMo). Some reports were too
severe. Gemini 3.8 Flash made blockers of the shared `--wrap` target, the
stale plan text and a missing `implied` unit test. Haiku made blockers of
five T1b test gaps.

## Per model

- **Opus 5.5**: best result, 10.5 of 11, and one of only two models to find
  K4. Strong extras: the cost reasoning for not caching ENAMETOOLONG is
  wrong, `//tools` falls outside the `syscalls_backing_users` genquery, and
  an exec failure conflicts with the `CommandRunner` contract. Its one wrong
  finding is a T1b blocker that calls the `waitpid` EINTR restart a retry
  loop, but style 1.12 lists EINTR restarts under "Not retry loops".
- **Gemini 4 Argon**: 10 of 11 with no wrong findings. It traced K5 through
  `Trace.tla`, but filed K4 only as a nit. It frames the `waitpid` loop as a
  reachable-cause problem rather than a retry loop (plausible). The most
  expensive run: $4.74, and 49 steps on T1a.
- **Sonnet 5.5**: 10 of 11. It missed K4 and filed T1b K2 as a nit. It
  raised the same false EINTR retry-loop blocker as Opus. At $0.92 it is the
  best value of the strong group.
- **DeepSeek V4.1 Flash**: 9 of 11 with no wrong findings, the strongest free
  model. It raised K2 as a blocker with a concrete case. The case is right
  for exfat but not for vfat, but the comment's claim is still false. It
  missed K4 and T1b K5.
- **Haiku 5.5**: 8 of 11 for $0.14, with no wrong findings and all four
  style-level keys. It checked the comment's kernel line numbers against
  `~/Sources/linux` (every correction is right) and the commit's
  failing-first line numbers too. It misses semantic findings that depend
  on repository conventions (T1b K2 and K5) and K4.
- **Big Pickle**: 7.5 of 11, but two findings are wrong. Its headline T1b
  blocker, that `bazel run` deadlocks, is false (see below). It also says
  `absl::ConsumePrefix` lives in `match.h`, but it is declared in `strip.h`,
  so following that fix breaks the build. Otherwise thorough.
- **MiMo V2.6 Flash**: 6.5 of 11, concise and verified, with no wrong
  findings. In its summary it endorsed the Probe comment's "exact" claim,
  which is false for exfat. It cited plan step 25.53, a section scrubbed
  from the T1b worktree: it read the committed tree, which is not outside
  the range, but the scrub leaked.
- **Gemini 3.8 Flash**: T1b is good (4.5) but T1a is 1/5. It missed the
  model, the comment length and the stale contract, and filled the gap with
  real but minor style findings (commit subjects, `const` locals,
  `ASSERT_FALSE`). It overrates severity, and at $1.79 Haiku beats it.
- **MiniMax M3.1 Flash**: 5.5 of 11. It is the only model to find the second
  format failure, `process_runner.h:21-22` (72dc9425 later fixed it), and it
  found the `implied` key nit. Its includes nit is half wrong (the same
  `strip.h` mistake as Big Pickle). It missed T1b K2, K4 and K5.
- **GLM-5.3 Flash**: T1a is 3/5, T1b only 1.5/6. Two findings are wrong: the
  deadlock blocker, and a missing `dcfs/fd.h` include that is in fact on
  line 22. It also declared `ExitCodeOf` "verified clean", which is K2. Some
  of its T1a prose is garbled ("Stale wording has no rule believer").
- **Flint 40B**: 3.5 of 11 with no wrong findings, in short output. It used
  about 50k output tokens per task for 2.5k characters of answer.
- **Beam**: on T1a it found K5 and correct kernel line errors. Its T1b
  answer is a single plausible line with no separate fix field. One finding
  is wrong: it said the commit names a test that does not exist, but the
  test existed at that commit.
- **Nemotron 3.5 Super VL**: answered "merge" on T1a with four nits and a
  false summary: it says the wrap went into "a separate qemu_cc_test
  target", but it went into the shared one. Found 1 of 6 on T1b.
- **Nemotron 3 Ultra**: 1 of 11. Two findings are wrong: it asks for the
  ` -- ` dash rule in bullet lists and calls the `fstatfs64` wrap "fragile".
  It wrote its findings in bold rather than plain lines. **It broke the
  brief** by writing `/tmp/opencode/model-trial/t1-25.52-slice2.review.md`.
- **Nemotron 3.5 Lightning**: on T1a it answered "fix first" with two
  findings, both wrong. The first is an unused `outcome` variable set to
  `kDecided`, but neither the variable nor that enumerator exists. The
  second, a blocker, says recorded negatives past the limit always go to
  the backing, but a recorded negative has `implied` false and is served.
  It wrote tables, not the line format, and one finding has no line. On
  T1b it answered "verdict: merge" and said there were no untested
  branches.
- **Gemini Flash-Lite**: "verdict: merge" on both tasks, nothing else.

## The `bazel run` deadlock claim (GLM, Big Pickle): not real

The claim: `bazel run //tools:test_first_tool` holds the server lock, so the
tool's child `bazel test` waits on it forever.

- How the tool runs Bazel at d6f899e2: `tools/test_first.cc:164-169` builds
  the argument list
  `bazel test --keep_going --test_output=errors --color=no --curses=no`,
  then `--bazel_flag` values, then the targets. `:184` runs
  `bazel query` the same way. `ProcessRunner` starts it with fork and execv.
  It passes no `--output_base` or other startup option, so the inner Bazel
  uses the outer one's server.
- That is not a deadlock, because `bazel run` releases the lock before the
  binary starts. The server finishes the command and tells the client which
  binary to exec ("it tells the client what binary it should exec() and with
  what arguments", Bazel's codebase guide). bazelbuild/bazel#2337, which GLM
  cites as recording the hang, was closed as fixed in July 2018: "Actual
  execution of the target now happens in the client and doesn't hold the
  server lock" (benjaminp), and ulfjack confirmed the fix in October 2018.
  The `--script_path` help text GLM quotes predates that change. The
  repository pins Bazel 9.2.0.
- Later commits did not change how Bazel is run. `git log` on main lists
  495923eb, ffa6ee36, d82f8168, then 75f49e8b to 4d25bdb5, and none adds an
  output base. Main's `tools/test_first.cc:165` and `:185` still run plain
  `bazel test` and `bazel query`.
- The documented command works in practice. `docs/plan/process.md:195` and
  `tools/agents/README.md:502` document
  `bazel run //tools:test_first_tool -- ...`, and `docs/plan/log.md` records
  ACCEPTED verdicts from it (for
  example the 5.19 merge at log.md:4634, and log.md:4746). A deadlock would
  have stopped every one of those.
- GLM's other evidence is `tools/reproducible_build.sh`, which uses a
  separate `--output_base` per build. That is because the gate builds two
  copies of the repository at different paths for comparison, not because
  of a lock.

Both candidates are therefore marked wrong for a false blocker.

## Tiering recommendation

- **Fit to review protocol steps (deciding reviewer):** Claude Opus 5.5 high
  and Gemini 4 Argon high. Claude Sonnet 5.5 high is acceptable: it missed
  only K4. In protocol review briefs, remind reviewers that style 1.12
  exempts EINTR restarts, because Opus and Sonnet both raised one as a
  blocker.
- **Fit for style review (deciding):** Claude Haiku 5.5 high (4/4 style
  keys, no wrong findings, $0.14) and DeepSeek V4.1 Flash (4/4 style, 5/7
  semantic, no wrong findings, free). DeepSeek is also the best free choice
  for a second protocol reviewer. Sonnet stays fit for both.
- **Only as a non-deciding second reviewer:** Big Pickle (good recall, but it
  states false blockers confidently, so verify every blocker), MiMo V2.6
  Flash, MiniMax M3.1 Flash, and Gemini 3.8 Flash (useful only for style,
  and costly). GLM-5.3 Flash and Flint 40B are marginal here: T1b recall
  1.5/6, and GLM also had a false blocker.
- **Unfit:** Beam, Nemotron 3.5 Lightning, Nemotron 3.5 Super VL,
  Nemotron 3 Ultra (it also broke the brief), and Gemini Flash-Lite.

## Yubaba (Qwen 3.8 27B), 2026-10-22

- 2026-10-22, T1b, yubaba/qwen3.8-27b#medium (full brief, session
  ses_e9db39a30ffe1bpfGjxAq5SyYo, about 2 h 30 min wall, queued behind
  other Yubaba runs): K3 found (ReadAll drops read errors, as a blocker);
  K1, K2, K4, K5, K6 missed. Recall 1 of 6 (style 1 of 3, semantic 0 of
  3). One extra, plausible and unverified: the //dcfs:syscalls_backing_users
  genquery's set() and scope leave out //tools, so the two new //tools
  dependents escape the golden (dcfs/BUILD.bazel:2184-2207 at d6f899e2).
  Verdict fix first (the key's review: fix first). With T1a about 1 of 5,
  Yubaba is not a reviewer.
- 2026-10-22, T4a (clerk batch 50 replay), yubaba/qwen3.8-27b#medium:
  content 8 of 8, format ok (11 fields, ASCII, no trailing space, +34/-9),
  brief ok (one commit, exact subject, five files), 0 invented facts. The
  trailer names "Qwen 3.8 27B (yubaba)" with Anthropic's noreply address.
  About 1 h 45 min wall, sharing the slot. PASS: clerk.
- 2026-10-22, T4b (read-only survey), yubaba/qwen3.8-27b#medium (rerun:
  the first run broke because dec-empty had just been set to deny tools;
  T4b now runs from /tmp/opencode/t4b-empty): 7 of 7 rows (fuse_request at
  :181, key :175, function right), triggers and bounds 14 of 14, other:
  right (backing.cc:2092 GetGroups), 0 false positives, total 7. PASS:
  survey.
