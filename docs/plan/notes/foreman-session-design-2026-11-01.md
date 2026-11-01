# Is a process per turn the right design for long-lived foremen?

Question (russ, 2026-11-01), for the C++ foreman port (F108) before slice 2
hardens the answer. Written by foreman-5.

## Conclusion

Keep one `claude -p --resume` process per turn for slice 2. (Corrected the
same day: the first version of this note said a stream-json process was not
documented to hold timers and treated that as a reason; it was a guess, and
the test in "Timer tests" below shows a long-lived stream-json process DOES
hold `CronCreate` and `ScheduleWakeup` timers, while a process whose stdin
is closed after its message does not. Timers are therefore a real reason to
build the long-lived form later, not a reason to rule it out.) The measured
cost is the length of the context each turn re-reads, not the process model,
and a long-lived stdin process would not change it: the prompt cache is
keyed by the prompt prefix on the server, not by a process. Add a context
policy instead (restart a coordinator from its handoff when its context
passes a threshold, batch messages). A long-lived process is worth building
for what a per-turn process cannot do (its own timers, shown to work below);
that is a separate slice with its own model of the turn end and of a stuck
process.

This note first answers for claude, then for agy and opencode (section
"The three CLIs"); the uniform answer is at the end of that section.

## Evidence

Measured from `~/.cache/dcfs/foreman-N.session.json.turns.jsonl` (the
`result` event of each `claude -p --resume` turn; `usage` is summed over the
API calls of the turn) and from this session's transcript
(`~/.claude/projects/.../9b2ca5a8-....jsonl`, an interactive long-lived
session):

| coordinator (design) | turns | cache creation per turn, mean | cold turns (creation > read) | cache read per turn, mean |
|---|---|---|---|---|
| foreman-6 (-p --resume) | 339 | 47k | 2 (max 914k) | 3.95M |
| foreman-7 (-p --resume) | 178 | 53k | 2 (max 898k) | 2.34M |
| foreman-8 (-p --resume) | 72 | 54k | 1 (max 918k) | 4.01M |
| foreman-9 (-p --resume) | 82 | 38k | 1 (max 833k) | 3.33M |
| foreman-10 (-p --resume) | 68 | 16k | 1 (max 196k) | 4.14M |
| foreman-11 (-p --resume) | 130 | 16k | 1 (max 993k) | 2.27M |
| foreman-5 (interactive, long-lived) | 2444 API calls | 4.7k per call | 19 calls over 20k = 7.9M of 11.6M | 450k per call |

- Under `-p --resume` a wake is mostly a cache read plus a small
  creation (new text appended): the process restart does not rebuild the
  cache. A cold rebuild (about 0.9M tokens) happened once or twice per
  coordinator in 68 to 339 turns.
- The long-lived interactive session pays the same two costs: 68% of its
  cache creation is 19 cold rebuilds (idle gaps beyond the cache lifetime,
  and compaction), and its 1.10 billion cache-read tokens dwarf its 11.6
  million creation tokens. At the API's relative prices (read 0.1x, write
  1.25x of input, from the pricing page; Max's own weights are not stated)
  reads are about 110M input-equivalents against 15M for creation, so the
  volume of context re-read per call is the larger cost, not the restarts.
  foreman-11's reading that creation is the expensive part holds per token
  but not in total, on this measurement.

## What the docs say (read before concluding)

- Cache: "By default, the cache has a 5-minute lifetime. The cache is
  refreshed for no additional cost each time the cached content is used."
  A 1-hour lifetime exists "at additional cost". Keys are "a cryptographic
  hash of the prompts up to the cache control point": identical prefixes
  hit, whichever process sends them.
  <https://platform.claude.com/docs/en/docs/build-with-claude/prompt-caching>
  Not stated there: whether the 1-hour lifetime is refreshed on a hit, and
  whether Claude Code requests it.
- Resume: "Sessions are saved continuously to local transcript files";
  `--resume` takes a session ID or a transcript path and "continues the
  conversation stored in that file"; a tool still running when the process
  ended "doesn't get rerun when you resume";
  `CLAUDE_CODE_RESUME_INTERRUPTED_TURN=1` continues an interrupted turn.
  <https://code.claude.com/docs/en/sessions.md>,
  <https://code.claude.com/docs/en/headless>
- Stdin: `--input-format stream-json` with `--replay-user-messages`; "a
  message still queued when the limit ends a turn stays queued and starts a
  new turn". What ends a stream-json process is not stated.
  <https://code.claude.com/docs/en/cli-reference>
- Timers: a `-p` run "waits for background work such as background
  commands, subagents and workflows, Monitor watches, and pending `/loop`
  wakeups", with a ceiling (`CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS`, default
  10 minutes); `/loop` wakeups are documented as not applying to
  `--input-format stream-json`. A per-turn process cannot hold a timer for
  hours (russ's crontab stays); whether a stream-json process can was not
  documented and is tested below (it can, with stdin held open).
  <https://code.claude.com/docs/en/headless>
- Compaction: `--autocompact`, `CLAUDE_CODE_AUTO_COMPACT_WINDOW` and
  `DISABLE_COMPACT` exist; headless behaviour is not stated.
  <https://code.claude.com/docs/en/cli-reference>

## Weighing

- Cache creation per wake: no difference between the designs; both depend on
  the gap since the last request (5 minutes by default) and on the prefix
  being identical. A long-lived process does not keep a cache warm past that
  lifetime.
- Crash recovery: `--resume` of the on-disk transcript is documented and
  survives a crash of either design; a long-lived process loses its
  in-memory queue, so the inbox (which is on disk) stays the source of
  truth in both.
- Hung turn: unchanged by the design; the inbox blocks behind it. A
  long-lived process makes it worse (one stuck turn, one stuck process, no
  restart boundary). Detection is F374.
- Timers and Monitor: only a long-lived process holds them (tested, "Timer
  tests"). The docs left it open; the test settles it for claude 2.1.316.
  Not a reason to change slice 2, which keeps the crontab for timers, but a
  reason to plan the long-lived slice.
- Cost lever that works under either design: context length. A coordinator
  that re-reads 2 to 4 million tokens per wake (sum over the turn's calls)
  should restart from its handoff when its context passes a threshold, and
  senders should batch. The threshold is not measured here; measure the
  cold rebuild against the savings per turn before fixing it.

## Not measured

Cost under Max's own token weights; whether Claude Code sets the 1-hour
lifetime; the effect of compaction in headless mode; the cache-creation
cost of a restart from the handoff versus a resume.

## The three CLIs (russ, 2026-11-01: the same question for agy and opencode)

Every coordinator today is a claude one (`foreman-N.session.json` backend
field: claude for 5 to 11), so there are no agy or opencode coordinator
measurements; what follows is what each CLI offers.

| | process per turn (today) | one long-lived process |
|---|---|---|
| claude | `claude -p --resume ID`, transcript on disk; measured above | `--input-format stream-json`; queued messages start new turns; what ends the process is not stated; holds `CronCreate` and `ScheduleWakeup` timers with stdin open (tested below) |
| agy | `agy -p= --conversation ID` with one stdin line, then EOF (`foreman_session.py` docstring) | works: stream-json, "one process serves several turns" (two prompts 75 s apart in one process), background completion wakes the agent in-session, one 31m40s task survived with stdin open (docs/plan/notes/agy-long-sessions.md, agy 1.4.2); but no turn-end event (`result` only at EOF or the next input), tool steps appear only when finished, the 30-minute cap applies at least to text-mode `-p` |
| opencode | `opencode run --session ID` (a client of the background service, or `--standalone` for a private server; `opencode run --help`, v2.1.2) | `opencode serve` is "the v2 API and web server" and `run --server URL` connects to it: the sessions already live in a long-lived server; the foreman is a thin client per turn |

- agy: a long-lived process works but cannot say when a turn ended, and the
  inbox model needs exactly that (`TurnEnd` releases the turn lock and lets
  the drainer re-list). The process-per-turn form keeps "the turn ended" as
  "the process exited". A killed background command cannot be resumed
  (agy-long-sessions.md section 3), the same limit in both forms.
- opencode: the long-lived server exists already; what a per-turn
  `opencode run` costs is a client start, not a session rebuild. Its
  models are mostly free or paid by plan, so there is no cache-creation
  cost to measure; the quota is requests and tokens per window.
- Guard parity: `lane_sandbox`, `bash_guard` and the F293 containment wrap a
  process the foreman starts. A per-turn process is wrapped the same way for
  all three CLIs; a long-lived server (opencode) or process (claude, agy)
  is wrapped once and serves many turns, so its sandbox is chosen at the
  first turn.

**One design across providers: a process per turn, resumed by session ID**
(`claude --resume`, `agy --conversation`, `opencode run --session`), with
the inbox, the turn lock and the kill-with-drainer rule of the merged
model. It is the only shape all three offer with a defined turn end; the
long-lived shapes differ (stream-json, stream-json without a turn end, an
HTTP server) and would each need their own model. Keep the door open for
opencode's server (it costs nothing: `run` already talks to it) and for a
claude stream-json process if a timer need arises (a separate slice with its
own model); revisit agy when its CLI emits a turn-end event.

## Timer tests (2026-11-01, russ's question: guessed or known?)

The earlier statement that stream-json sessions "cannot hold timers" was a
guess (the docs say nothing against it). Tested with a scratch driver in
`/tmp/dcfs-timer-test` (not in the repo; it spawns one process, writes one
user line, keeps stdin open, timestamps every stdout line, closes stdin at a
deadline and waits for the exact PID). Host clock America/Los_Angeles.

claude 2.1.316 (Claude Code), model claude-haiku-5-5, cwd a scratch
directory, command:

```
claude -p --model claude-haiku-5-5 --input-format stream-json \
  --output-format stream-json --verbose --permission-mode bypassPermissions \
  --no-session-persistence
```

| test | stdin | tool the model called | result |
|---|---|---|---|
| t1 | held open, nothing sent after the first message | `CronCreate` one-shot "26 8 1 11 *", `recurring: false` ("Session-only ... dies when Claude exits") | turn ended at 8 s with SCHEDULED; at 91 s a new `init` and a new turn printed the marker `TIMER-FIRED-A`, with no input |
| t2 | held open | `ScheduleWakeup` delaySeconds 60 | wakeup "scheduled for 08:32:00 (in 100s)"; at 103 s a new turn printed `TIMER-FIRED-B` |
| t3 | closed right after the first message | `CronCreate` one-shot 2 minutes out | turn ended at 7 s, stdout EOF and exit at 8 s, rc 0: the timer was lost, no marker |

So a long-lived stream-json claude process holds both timer tools and wakes
itself on them; a per-turn process (stdin closed) exits at the end of the
turn and drops them. (The headless page's sentence that a `-p` run waits
for "pending `/loop` wakeups" did not hold for `CronCreate` with stdin
closed on stream-json input; not tested for text-prompt `-p`.) Not tested:
how long such a process lives, its behaviour across compaction, a
`ScheduleWakeup` with stdin closed, and survival of the timers across
`--resume` (the tool text says they die with the process).

agy 1.4.12, model gemini-3.8-flash-low, command:

```
agy --model gemini-3.8-flash-low --dangerously-skip-permissions \
  --input-format stream-json --output-format stream-json -p=
```

The `init` event lists a
`schedule` tool (and `wait`, `wait_5_seconds`, `manage_task`). Asked to
schedule a one-shot 60 s out with stdin held open (a1), the `schedule` step
ran 60 s and finished at 64.8 s, then a `system_message` and the marker
`TIMER-FIRED-D` arrived in the same turn; the process stayed alive with
stdin open until the driver closed it. With stdin closed (a2, 45 s) the
`schedule` step ran 45.1 s and the marker `TIMER-FIRED-E` arrived, `result`
SUCCESS after 49.6 s. So agy's `schedule` blocks its turn for the delay and
then runs the task; it is an in-turn wait, not a detached timer, and works
the same with stdin closed. Whether it survives longer delays than the
30-minute wait cap of agy-long-sessions.md is not tested.

opencode: no scheduling tool was looked for; `opencode serve` keeps sessions
alive, but a timer there would be the foreman's own (not tested).

All test processes were stopped by their exact PIDs (1774939, 1782070,
1782071, 1800694; the agy a2 run ended by itself); none is left running.
