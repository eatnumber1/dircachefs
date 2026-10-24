# Totoro screens cited lines against their comments: the measurement (25.106)

2026-10-24. Plan step 25.106
(docs/plan/phases/25-style-convergence.md, "25.106 Totoro screens citations
against comments"). The tool is `tools/agents/citation_screen.py`
(`tools/agents/README.md`, "citation_screen"). This note is the measurement the
step requires before any run on the tree, and its recommendation.

## What was measured

A labelled set of 39 citations, 38 of them fetchable (one seeded line went past
the end of a short file, so 19 right and 19 wrong):
`docs/plan/notes/citation-screen-labels-2026-10-24.jsonl`, each row with its
`label` and the `label_source` that says why.

- Right, 19. Twelve are citations from `dcfs/` where the symbol the claim
  names stands on the cited line (read by hand against the v7.3-rc7 lines).
  Seven are from the review ledger (`docs/plan/review-findings.tsv`) or were
  read by hand: rows 97, 166, 167 as the reviewers corrected them
  (fs/readdir.c:366, fs/readdir.c:524, fs/namei.c:5945), vfs.rst:718 for "later
  fsyncs return 0", fs/ext4/dir.c:413 and fs/fuse/dir.c:2439 (row 282), and
  fs/fuse/dir.c:2231-2234 (row 184).
- Wrong, real, 4. The ledger's stale citations with the text they had in
  history: row 97 (fs/readdir.c:360, the signal check is at 366), row 166
  (fs/readdir.c:519, EOVERFLOW is at 524), row 167 (fs/namei.c:5916, the check
  is at 5945), and row 169 (vfs.rst:718 cited for "the pages it could not write
  may never reach the disk", which it does not say). Ledger row 118's five stale
  fs/namei.c lines are not here: the text they were cited in is not in the
  history.
- Wrong, seeded, 15. Nine right citations with the cited line moved 137 lines
  (`seed --shift`, 137 up when the line is past 137) and six with the claim of
  another citation (`seed --swap`).

Three citations that were read and dropped because the label was not clear
(fs/namei.c:6402 "the kernel puts no cap on a target's length", where
readlink_copy does cap the copy at the caller's buffer; fs/attr.c:63-77, whose
claim also rests on another function; fs/locks.c:2224-2238, where
-ERESTARTSYS is not on the cited lines). A first trial on the first one found
totoro and the reviewer agreeing with each other against the label.

Every run: the pair is the comment's sentence with the sentence before it, and
the cited lines with 3 lines before and 8 after, numbered. The screen is
`citation_screen.py screen` with `totoro/qwen3.5-9b`, `--transport http`; the
stronger model is the first of the dcfs-reviewer chain at the time
(`opencode-go/gemini-4-argon-contributor`), called through opencode.

## Results

A *flag* is any answer but `supports`. A *hit* is a wrong citation flagged, a
*miss* a wrong one not flagged, a *false alarm* a right one flagged.

| Run | Hits (19 wrong) | Misses | False alarms (19 right) |
|---|---|---|---|
| Totoro's answer alone | 18 | 1 | 14 |
| Totoro, then the stronger model's confirmation | 17 | 2 | 0 |
| The stronger model alone as the screen (same prompt) | 19 | 0 | 9 |
| The stronger model alone, then its own confirmation | 19 | 0 | 1 |

By kind, flagged by totoro / confirmed by the stronger model, then the same
for the stronger model alone (`results-http`, `results-argon`):

| Kind | Totoro: flagged / confirmed | Stronger model alone: flagged / confirmed |
|---|---|---|
| Right, anchored (12) | 10 / 0 | 7 / 1 |
| Right, ledger or by hand (7) | 4 / 0 | 2 / 0 |
| Wrong, real (4) | 3 / 2 | 4 / 4 |
| Wrong, line moved (9) | 9 / 9 | 9 / 9 |
| Wrong, claim swapped (6) | 6 / 6 | 6 / 6 |

Totoro's answers: 31 `does not`, 6 `supports`, 1 `cannot tell`; none failed
the strict parse over HTTP. The stronger model alone: 17 `does not`,
11 `cannot tell`, 10 `supports`. Totoro sent 32 of 38 pairs (84%) on to the
stronger model.

The raw results are `citation-screen-results-http-2026-10-24.jsonl` and
`citation-screen-results-argon-2026-10-24.jsonl` (the cited lines are left
out; `pairs --labels` fetches them again).

What the misses were:

- Totoro answered `supports` to row 169's over-claim (vfs.rst:718 says later
  requests return 0, and the claim goes on to say the pages may never reach the
  disk). The stronger model alone caught it.
- Row 97 (fs/readdir.c:360, the signal check is at 366): totoro flagged it, the
  stronger model rejected the flag because line 366 is inside the 8 lines after
  the cited one that the prompt shows. Row 166 (519 against 524) is also inside
  the window but was confirmed. A citation that is wrong by up to 8 lines is
  the hard case for a window; two of the four real wrong citations (two of the
  three wrong-line ones) were of this kind (360 and 519 are 6 and 5 lines
  off).

## Totoro's calls

- Through `opencode run --agent closed-book` (the route in `OPENCODE.local.md`),
  with `/no_think` on the prompt, 8 pairs took 5 to 7 minutes each, escalation
  included. Of the 8 answers, 3 were prose or a one-line form that the strict
  parse rejected (`does not - the cited line ...`), 3 parsed, and 2 ran past the
  10-minute limit. The request of one of those kept generating, more than
  75,000 tokens for a two-line answer, through the kill of the client and an
  interrupt of its session, and for about an hour held the server's one slot:
  every call behind it queued. opencode sends no token limit to this provider.
- Over `--transport http` (the same prompt, `max_tokens` 300,
  `enable_thinking` false in the request) all 38 pairs took about 12 minutes,
  the stronger model's confirmations included, with no parse failure and no
  timeout. The tool defaults to that route; `--transport opencode` is kept.

Docs: the `opencode run` and `opencode api` flags and the OpenAPI routes were
read from `opencode run --help` and `/openapi.json` of the running service. The
llama.cpp server's `chat_template_kwargs`, `max_tokens` and `/slots` and Qwen's
`enable_thinking` and `/no_think` were used without reading their docs: the
fetch of both pages was denied in this session. What they do here was observed
(the answers came short and in the asked form), not read.

## Reading the numbers

- Totoro flags almost everything: 14 of 19 right citations (74%). It reads
  "the cited lines show a call, not what the call does" as `does not`. As a
  filter it spares the stronger model 6 of 38 pairs. It hid one of the 19 wrong
  ones that the stronger model finds alone.
- The stronger model's confirmation is what makes the pipeline usable: 0 false
  alarms in 19, because it rejects totoro's doubts that the lines do not
  contradict. Seen alone, the stronger model flags 9 right ones and confirms 1,
  and misses nothing here. The confirmation sees totoro's reason, which may
  anchor it; this run does not separate that.
- The seeded half is easy: all 15 moved or swapped citations were flagged by
  both routes and confirmed. The real half is 4 citations and says little more
  than "the pipeline loses what the window shows" (2 of 4 confirmed, against 4
  of 4 for the stronger model alone).
- Sizes are small (19 and 19). The right half was labelled by anchor and by
  reading, so a right citation the labeller misjudged would count as a false
  alarm; three were dropped for that reason. These are counts, not rates.

## Recommendation

The pipeline is the stronger model alone as the screen, then its own
confirmation of every doubt (`citation_screen.py screen` with no `--model`).
Totoro screens first only with `--model totoro/qwen3.5-9b`. Read the result as
a floor. The orchestrator ruled this on 2026-10-24 from the measured table
above, not from a new run.

Why, from the table:

- Totoro as the first screen hid a real wrong citation (row 169, a miss in the
  "Totoro, then the stronger model's confirmation" row: 17 hits of 19, against
  19 of 19 for the stronger model alone) and spared the stronger model only 6
  of 38 pairs (it sent 32, 84%).
- The stronger model alone, then its own confirmation, found 19 of 19 wrong
  citations with 1 false alarm in 19 right ones. Totoro's filter saves almost
  nothing and costs recall.
- The stronger model runs on the OpenCode Go subscription, which has to be
  spent before it resets anyway, so sending it every pair costs nothing that
  would otherwise be kept.

It is still a floor: the window shows 3 lines before and 8 after the cited
ones, so it misses a wrong citation that the window covers (up to 8 lines off;
row 97's stale line 360 against 366 was rejected for that reason), and a
claim that is partly supported. A clean result does not say the tree's
citations are right. A later round that wants fewer misses can show only the
cited line and 2 lines around it, or the whole function; neither is tried
here.

The tree run below used the earlier pipeline (totoro, then the confirmation),
the second row of the first table. It was not rerun with
the new default: a rerun is about 65 stronger-model calls and its result
would not change the ruling. Its follow-ups, F62 and F63, stand.

The run on `dcfs/` is the last section; the follow-up rows it produced are
F62 and F63 in `docs/plan/followups.tsv` (owner foreman, not fixed in this
step).

## The run on `dcfs/`

`citation_screen.py screen --repo . --kernel-tree ~/Sources/linux ... dcfs`,
the configuration of the "Totoro, then the stronger model's confirmation" row
(the pipeline before the ruling above); results in
`citation-screen-results-tree-2026-10-24.jsonl` (the cited lines left out).

- 72 citations found in `dcfs/`: 65 pairs (64 kernel at v7.3-rc7, 1 man page)
  and 7 skipped. One names a kernel path with no version. The other 6 are the
  citations of `dcfs/dir_cache_fs.cc:67-90`, all at v7.3-rc7: the version
  pattern refused a version followed by a sentence-ending period
  (`(All Linux v7.3-rc7.)`), so they were skipped as "kernel version not
  available". That is a defect, fixed after the run (the commit that follows
  its tests-only commit); the 6 are run below. (`v2.41`, util-linux, appears
  once, at `dcfs/mount_dcfs.h:68`, with no line number, so it is not a
  citation.)
- Totoro answered `supports` to 24 and `does not` to 41; none failed the
  strict parse and none timed out. The stronger model rejected 37 of the 41
  doubts and confirmed 4. The run took about 25 minutes.
- Of the 4 confirmed, read by hand against the source:
  - `dcfs/backing.cc:653` cites `fs/ext4/super.c:7021`, a closing brace;
    `f_namelen = EXT4_NAME_LEN` is at line 7012 at v7.3-rc7 (the xfs and btrfs
    lines in the same comment are right). A real mismatch: follow-up F62.
  - `dcfs/testonly/process.cc:38` says 127 is the status a shell gives "a
    command it cannot run" and cites bash(1) EXIT STATUS, which says 127 is
    "a command is not found" and 126 "found but not executable". A real
    mismatch of wording: follow-up F63.
  - `dcfs/backing.cc:107`, `fs/proc/base.c:2660`: the line is the signature
    of `proc_pident_instantiate`, cited for the function ("set no i_size"),
    and the prompt shows only 8 lines of it. Not a mismatch: a false alarm of
    the confirmation.
  - `dcfs/capability_set.h:9`, `include/linux/capability.h:24`: the line
    declares `kernel_cap_t`; the claim also says "bit n for capability n",
    which the line does not show. Partly supported; not filed.
- So the tree run confirmed 2 mismatches and 2 false alarms in 65 pairs. The
  false alarms are of a kind the measurement did not contain: a function
  cited by its first line, whose body the window does not reach.
- The 6 citations of `dcfs/dir_cache_fs.cc:67-90`, run after the fix with the
  new default (the stronger model screening, then confirming; their results
  are the last 6 rows of the results file): 2 `supports` (`fs/open.c:816-818`
  and `fs/open.c:57`) and 4 `cannot tell`, of which the stronger model
  confirmed 1 and rejected 3. The confirmed one is `fs/posix_acl.c:611`, the
  signature of `posix_acl_chmod`, cited for what the function does: a false
  alarm of the same kind as `fs/proc/base.c:2660` above. The tree is now 71
  pairs and 5 confirmed: 2 mismatches and 3 false alarms.
- The 24 `supports` answers were not read; on the labelled set totoro's
  `supports` was right for 5 of 6.
