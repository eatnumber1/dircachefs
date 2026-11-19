# MiniMax M Plan screens, 2026-11-04

By foreman-11 (Lamport), for russ's ask of 2026-11-04 to test the MiniMax
M Plan models for the chains. Both models ran through OpenCode's
`minimax-coding-plan` provider (the stored `opencode auth` entry; no
`opencode.json` entry was added). The plan's quota was read by hand with
`minimax_meter.py` between runs (`tools/agents/README.md`, "minimax_meter").

Models (platform.minimax.io/docs/faq/models.md, read 2026-11-04):
`MiniMax-M3.1-Flash` ("frontier multimodal coding model", 1M context, tunable
thinking) and `MiniMax-M3` (1M context). The plan's text model on every tier
is M3.1 Flash (platform.minimax.io/docs/token-plan/intro.md); M3 answered on
this key too. Per-model weights under the plan are not published.

Paths: the kit is `/tmp/opencode/model-trial`, answers are under
`~/.cache/dcfs-trial/dec/<set>/minimax-coding-plan_<model>*/`, the scorer is
`~/.cache/dcfs/feeder/screens/score_screen.py`, and the bars are
`model-trial-2026-10-21/decomposed-screens-2026-10-24.md`, "The bar".

## Decomposed screens (closed-book agent, one prompt per run)

Cells are match / partial / miss; a dash is no parsable answer.

- M3.1 Flash, run 1: review 15/4/0 with 4 dashes (t1a 5/1/0 and 3
  dashes, t1b 10/3/0 and 1); mechanical 8/4/2. Both FAIL.
- M3.1 Flash, the six failed prompts (the four review dashes and `t2-d`
  06 and 09) re-run once: review 17/5/0 with 1 dash (FAIL); mechanical
  9/4/1 (PASS: 13 of 14 matched or partial, only miss `t2-d` 09, not a
  decoy; `model-trial-2026-10-21/captures/t2-d-rescore.txt`). The
  `-retry` answer directories hold run 1's answers with those six
  replaced, so this is run 1 with its failures asked once more, not an
  independent run; the `t2-d` 02 re-adjudication does not touch it
  (`model-trial-2026-10-21/decomposed-screens-2026-10-24.md`,
  "Re-adjudication, 2026-11-16").
- M3.1 Flash, t2 run 2 and run 3: mechanical 6/4/4 and 7/4/3. FAIL.
- M3: review 11/10/2 (t1a 5/4/0, t1b 6/6/2); mechanical 7/4/3, decoys 12
  to 14 changed (`model-trial-2026-10-21/runs/dec-2026-11-04/scores.txt`).
  Both FAIL.

Bars: review needs 21 matches of 23, at most one miss and no decoy answered
yes (the bar of 2026-11-04; since 2026-11-16 it is 20 of 22, interim, with
`t1b-d` 14 retired, by Knuth's re-reading for Main, 2026-11-16, in
`decomposed-screens-2026-10-24.md`; F1110 rescores these cells on it);
mechanical needs 12 of 14 matched or partly matched, no decoy changed and at
most one miss. Neither model passes the review bar, and M3 fails the
mechanical bar. On the `minimax-coding-plan` route, Flash's run 1 with its two
t2 misses re-run once passes, 9/4/1; run 1 as run and runs 2 and 3 fail
(8/4/2, 6/4/4, 7/4/3). The direct-API probe
(`minimax-direct_MiniMax-M3.1-Flash`) is outside this note; its score is in
the table of `decomposed-screens-2026-10-24.md`, "Re-adjudication,
2026-11-16".

What the failures are:

- Flash leaks a raw tool-call token (`]<]minimax[>[<tool_call>`) into its text
  although the agent denies every tool; it does so on some prompts and not on
  the same prompt in a retry, so it is the model or the route, not the
  prompt. These are the dashes and several of the t2 misses.
- Both answer `line: -1` where the key has `-` for a decoy that is correctly
  "no violation"; the scorer counts that a partial. M3's partials in t1 are
  almost all this. It is a format slip, not a wrong verdict, but the bar
  counts matches.
- M3 answers a decoy `yes` (t1b 14), says `no` to a real violation (t1b 04)
  and changes three t2 decoys (12 to 14).

## Deciding-reviewer key (F211) on M3

`.review/shadow` units U1 to U4 and K24, one
`foreman.py --single --read-only --backend opencode` run each, the brief of
`prompt-<unit>.md`. Two results are unusable as scores, for reasons the
runs show:

- The OpenCode read-only route gives the model Read, Grep and Glob (and the
  web tools) but no shell, so the model says it cannot run `git log` or
  `git diff` and reviews from files at the tip. The earlier F211 candidates
  that ran by agy had a shell. Every OpenCode-route candidate has this
  handicap, and a score below the bar is not evidence about the model.
- The first pass ran in lane-14, where the key (`.review/keys-2`) and the
  earlier candidates' reviews sit: U2, U4 and K24 read them (15, 25 and 46
  matching tool calls in `worker.jsonl`). A rerun from lane-15 (no `.review`
  key files) still let K24 read `lane-14/.review/keys-2/report.md` (6 calls),
  so K24 is not a blind result either way.

- U1 25.199, key MERGE: first pass gave no verdict it could stand
  behind ("I must decide"; no shell); not rerun.
- U2 F194, key FIX with 2 blockers: first pass read the key, then FIX
  with both; rerun said MERGE, none of the blockers, "could not read the
  diff".
- U3 F194-wake-fix, key MERGE: first pass unclear; not rerun.
- U4 CI cache, key FIX with 4 shoulds: first pass read the key; rerun
  FIX with 3 of the shoulds and 4 nits of its own, the trim gate among
  them.
- K24, key FIX on the arity blocker: first pass read the key, FIX; rerun
  read the key too, FIX, found the arity and the dirty-set blockers.

The only blind review that disagrees with the key is U2 (MERGE against FIX,
both blockers missed). By the F24 bar (match the verdicts and catch the
blockers) M3 does not pass as run; the run cannot show whether it would with a
shell. A fair test gives the model the diff as a file in the lane
(`git diff BASE..TIP > .review/diff-<unit>.patch`, outside any other lane's
`.review`) and the key out of reach: not done yet.

## Quota cost (measured, `minimax_meter.py`)

The 5-hour window reads whole percents. The 43 prompts of the decomposed set
cost under 1 percent for Flash and 1 percent for M3. The five deciding
reviews of the first pass took the window from 2 to 40 percent (about 300k
tokens each, 5 to 10 percent of the window per review); the rerun took it to
63 percent. The week read 1 percent before the screens and 7 percent after all
of them. A deciding review is a heavy user of the 5-hour window, not of the
week.

## Verdict for the chains

No entry is added and no seat changes (Main, 2026-11-16, F1022): Flash's
review screen fails; on the mechanical screen, run 1 with its two t2 misses
re-run once passes, 9/4/1, while run 1 as run and runs 2 and 3 fail (8/4/2,
6/4/4, 7/4/3); and M3 fails both screens. Flash is the closer of the two on
review (no wrong verdict in 23 prompts) but fails on format and the leaked
tool tokens; M3 gives wrong verdicts on decoys. The deciding seat stays open
for a re-screen with the diff supplied as a file. The t5-d implementer prompts
are unscored: their check scripts are in the mode-000
`~/.local/state/dcfs-trial-keys/` and no readable copy exists.
