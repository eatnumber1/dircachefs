# The foreman in C++: what is left to port (F108)

Status: design note by the F108 worker, 2026-10-31; no code is changed. It
extends
[the C++ foreman design](/docs/plan/notes/foreman-cpp-design-2026-10-27.md)
(stages 1 to 4a are on main) and ports only what survives the 2026-10-30
deletions (`docs/plan/problems.md:54-57`).

## Intent, requirements, property, check
([design from intent](/docs/rules/process/design-from-intent.md))

- **Intent.** russ, 2026-10-30: "Keep the rewrite of the foreman going. I want
  to move away from Python still so whatever is left of our process will apply
  to that code too."
- **Requirements.** (R1) The foreman meets dcfs's bar: test first, coverage,
  warnings as errors, review. (R2) The 14 rows of section 1 keep their
  behavior. (R3) Nothing deleted on 2026-10-30 is ported. (R4) A message to a
  foreman never waits behind a running turn. (R5) Every step is journaled.
- **Property and check.** R4 and R5 are modelled first (section 4). Done: the
  Python foreman is deleted and each kept row has a C++ test that failed first.

On main: `foreman launch`, `stop`, `wait` (`foreman_main.cc:94-138`); claim and
preflight (`foreman_launch.cc:93-104`); an owner running a worker then a
reviewer (`foreman_owner.h:5-26`); the opencode backend alone; an unwired
outbox (`formal/README-foreman.md:274`). Missing: claude and agy backends, fix
rounds, history check, summary, ledger, meters, notice, session.

## 1. What survives

`problems.md:59-60` names 12 rows, and `docs/plan/followups.tsv` marks the same
12 "the C++ foreman must keep this behavior". I add **F194** (a run is
detached, its end resumes the launcher) and **F218 part 1** (gating checks run
from main in `<lane>.gate`). I read "the F218 self-check" of the deletions as
part 2, the checker-changes-alone rule; unverified. F248 is in section 4, F260
in the second table. "Python today" says whether a C++ test ports a behavior or
adds one.

| Behavior | Python today | Row | Why |
|---|---|---|---|
| An agy `AGY_ERROR` / `RESOURCE_EXHAUSTED` line is fatal | No: an undecodable agy line is skipped (`foreman.py:2810-2815`) | F27 | a quota line left the run waiting |
| The opencode worker prompt says to commit with the message inline by heredoc | No (no `git commit` text in `foreman.py`) | F66 | a refused call ended the run |
| A reply is matched to the message it answers | No: `turn` stops at the first `result` (`:2396-2411`), `command` likewise (`:2434-2454`) | F86 | an unsolicited turn shifts every pairing |
| A read-only claude survey: dontAsk, `--tools`, `--allowedTools`, `--strict-mcp-config` | Yes (`:1881-1893`) | F130 | plan mode answered Haiku with Sonnet |
| opencode jobs may webfetch and websearch; the Bazel-output read permission applies | No: `OPENCODE_DENIED` denies both (`:173-174`); the C++ copies it (`foreman_opencode.cc:56`) | F142 | research could not fetch a source |
| A review prompt is bounded; overflow fails the review, not the run | No: the whole diff is inlined (`:2875-2884`) | F166 | 25.170j failed after every test passed |
| The worker's first test commits are reviewed before the fix | No | F181 | the history check cannot judge a shallow test |
| No commit is not "done"; slow tests run detached | Half: foreground text yes (`:236-242`); no commit is skipped (`:3441`) | F203 | 25.190 said done with nothing committed |
| Two Haiku rounds, a deciding review, two deciding rounds, then Main | Haiku rounds yes (`:4399`); deciding is the dispatcher's (`:339-371`) | F205 | 25.177, .179, .193 churned |
| A lane argument that is not a directory is refused first | No (`Claim::Acquire(options.lane)`, `foreman_launch.cc:97`, is C++'s first use) | F243 | crashed twice on 2026-10-27 |
| `bash_guard` rules reach the worker's prompt | Yes (`:658-661`, a Python import of `bash_guard.RULE_SUMMARY`) | F272 | four workers were stopped (F256) |
| The opencode config denies Bazel-cache paths to bash | No: `bash="allow"` (`:784`) | F274 | mechanical, not by prompt |
| A run is its own session and group; its end resumes its launcher | Yes (`:4500-4514`, `:1714-1735`); C++ `foreman_owner.cc:477` | F194 | a coordinator's exit must not kill a run |
| Gating checks run from main's tip in `<lane>.gate` | Yes (`:3355-3405`) | F218 | a branch must not loosen its checker |

Other behavior the process depends on, also kept (`foreman.py`):

| Behavior | Source | Note |
|---|---|---|
| Run directory: `usage.before/after`, `<role>.jsonl/.out`, `tokens.json`, `summary.md`, `report.md`, `journal.jsonl` | `:3554-3641`, `:4045-4136` | journal is ported |
| Backend choice, paid-provider refusal, `--model` required, F number issued (F260) | `:313`, `:586-636`, `:4721-4731`, `:1320` | |
| Branch never reset over commits; main checkout read-only; brief naming main refused | `:1358-1396`, `:1272-1317`, `:3813-3825` | first is ported |
| Review chain, fix prompt, history verdicts, plan-only skip; meters and refusals | `:3019-3346`, `:3523-3551`, `:1445-1678`, `:3926-4029` | decision 2 |
| Ledger row, dashboard refresh, end-of-run notice | `:1153-1225`, `:1693-1759`, `:4488-4497` | section 2 |

## 2. What is dead

The foreman files hold no `MAX_UNVERIFIED`, `MAIN_LEDGER`, large tier, review
findings, model coverage, regime, F307, F308, F312 or F314 to F316 (grepped);
a comment names F218 (`foreman.py:3359`). D2 is done: `record_ledger_row`
calls `dashboard_lanes.py ledger add` (`:1198-1220`), which writes
`~/.cache/dcfs-dashboard/dispatch_ledger.tsv` (`dashboard_base.py:49`);
`foreman_test.py:2170` pins the repo ledger untouched. Dropped otherwise:

- Replaced in C++: `RunJournal` (`:2023-2176`), `start_child` and the stop
  handlers (`:2178-2276`), the `--detach` re-exec (`:4500-4514`), the branch
  reset (`:1399-1420`). Dead: `DEFAULT_FOREMAN_BASE` (`:115-118`), the
  scratchpad default (`main-handoff-2026-10-30.md:72`).
- OpenRouter: meter, price cap, `--allow-expensive` (`:3847-3884`,
  `:4073-4096`, `:4636`). No 2026-10-30 note uses it; that nobody does is
  unverified (decision 1).
- The `/context` and `/compact` pauses (`:4318-4362`, `:2279-2479`) if claude
  runs one process per turn (decision 3); `--autocompact` stays (`:1896`).
- `foreman_session.py` and the per-route lock of `wake_orchestrator.py`
  (`:208-217`); its `claude-code` route (`:116-125`) stays as a transport.
  Kept: claude, opencode and agy (`main-handoff-2026-10-30.md:46-95`).

## 3. Port order

The production path: refusals -> claim and preflight -> run directory -> owner
-> worker turn -> history check -> reviews and fixes -> summary, tokens, ledger
row -> notice to the launcher -> release. Each slice names its step
([design note path](/docs/rules/process/design-note-path.md)).

| Slice | Step | Behavior | Tests (failing first) |
|---|---|---|---|
| 1 | worker turn to ledger row, opencode | `--single` and `--read-only`: `summary.md`, `tokens.json`, `report.md`, ledger row (shell out to `dashboard_lanes.py`), refresh; history check (gate checkout, `commit_subjects.sh`, `test_first_tool` via `ProcessRunner`); no commit = failed (F203); F243; F260; F142, F274, F66 | fake opencode as `foreman_owner_backend_test.cc`; real git repos as `foreman_preflight_test.cc`; a branch that edits `test_first.cc` |
| 2 | worker turn, claude | `ClaudeBackend`: flags (F130), stream-json to `TurnResult`, denial kills the child (`:2364-2373`), one process per turn (F86), F272 text from a data file | fake claude over `testdata/claude_session_excerpt.jsonl`, `claude_denial_then_alternate.jsonl`, an extra turn |
| 3 | notice to the launcher | the session and inbox of section 4; the owner's end enqueues | model first; a fake CLI blocked mid-turn while a second sender returns |
| 4 | reviews and fixes | roles per round; F205 caps; diff to a file (F166); history into the fix prompt; F181 pause | scripted verdicts; a 30-file diff stays under the bound |
| 5 | dispatch refusals | meters via the `--*-cmd` seams, Go cap, reserve, deciding entry, paid refusal | fake meter commands; a refusal leaves no directory |
| 6 | agy | `AgyBackend`, F27 | `testdata/gemini_worker_excerpt.jsonl` plus a `RESOURCE_EXHAUSTED` line |
| 7 | delete | `foreman.py`, `foreman_session.py`, the freeze rule | `repo_shape` |

Tests are host-only `cc_test`s (`BUILD.bazel:1160`): fake CLIs need neither
root nor the kernel (`docs/rules/style/tests-in-qemu.md:16-19`). Slice 4 needs
the model changed first: `Reserve` allows each role once (`foreman.tla:90`).

**Risks.**

- The owner reads a turn's output only after the child exits
  (`foreman_owner.cc:343`); the denial stop needs events as they arrive, so
  the poll loop needs a line reader.
- A stop signals the group (`foreman_owner.cc:435-444`); descendants that
  leave it survive (`README-foreman.md:313-314`). The Go job cap counts
  foremen in `/proc` (`:1597`); C++ owners must be countable too.

## 4. A message must not wait behind a running turn

**The failure.** `foreman_session.py` `turn` holds `flock(LOCK_EX)` on
`STATE.lock` (`:48-49`) across the whole CLI turn (`:132-139`), hours when it
waits on a long Bazel run. Every other sender blocks in `flock(2)` with no
timeout: Main relaying russ's message, and each run's end wake
(`foreman.py:1727-1730`), whose run then keeps its lane claim. A message
reaches the pending file only after the lock is held (`:90-106`), so a blocked
one is in no durable place (`main-handoff-2026-10-30.md:91-93`). Pending is
cleared when the CLI exits 0 (`:188`), not when the model has read it.

**The design.** One `foreman session STATE` process per foreman, the receiver.
Its turn is the backend's resume form on every provider (F248):
`claude -p --resume`, `opencode run --session`, `agy --conversation`
(`foreman_session.py:120-130`).

- **Send takes no lock.** `foreman send STATE MESSAGE` writes one file in
  `STATE.d/inbox/` (temp file, fsync, rename, fsync of the directory: the
  `Outbox::Enqueue` pattern, `foreman_outbox.h:42-52`) and prints its id.
- **Read is the ack.** The session sleeps in `poll` on the inbox and its turn's
  pidfd. Idle, it takes the inbox in name order, journals `read` per id and
  runs one turn; the CLI's exit is not an ack. A taken message whose turn died
  is redelivered at restart: at-least-once with ids, as `README.md:1774-1776`
  accepts.
- **During a turn** a message waits for the turn boundary. Faster paths, none
  relied on until probed with the real CLI, which this note did not run (quotes
  from code.claude.com/docs/en/headless and `/cli-reference`, read 2026-10-31):
  `foreman send --interrupt` sends SIGINT ("To end the turn instead, send
  SIGINT"; its effect on a running tool: unverified); a PostToolUse hook prints
  the inbox as `additionalContext`, as the repo does for the orchestrator
  (`README.md:120-123`; under `claude -p`: unverified); a held-open stdin (the
  reference says only that a message queued when `--max-turns` ends a turn
  "stays queued"; unverified).

**The model.** Still true: the run lifecycle, `Admit` to `Release`,
`LaneExclusive`, `NoOrphans`, `StopExact`, `RefusalUnchanged`, replayed on C++
journals (`README-foreman.md:41-46`, `:249-272`). To change:

- `Wait` is a one-way registration (`foreman.tla:146-148`) and `Deliver` needs
  the owner waiting (`:132`): no busy receiver, so the lock cannot be shown.
  The receiver gets `idle`, `busy`, `dead`; `Deliver` splits into `Enqueue`
  (always enabled, durable across `Crash`) and `Read` (the ack). Add the
  sender russ/Main, the turn lock as a known-bug configuration, session crash
  with redelivery, `Interrupt`.
- Properties: `EnqueueNeverBlocks` (safety); `EveryMessageAcknowledged` for an
  idle receiver; under "a turn ends or is interrupted", an ack within one turn.
- Stale anyway: one `Reserve` per role, no failed `Final`
  (`README-foreman.md:232-236`), `turn_failed`, `no_job_complete` (`:295-305`),
  the F181 pause, the F203 empty outcome.

The model and its trace spec come first
([model everything](/docs/rules/process/formal-model-everything.md)); neither
is written here.

## 5. Open decisions for russ

1. **Backends.** Claude and opencode first, agy last; drop OpenRouter unless
   you still use it. Recommend yes: 63 fewer lines (`foreman.py` `:3847-3884`,
   `:4073-4096`, `:4636`, counted from section 2).
2. **The Python meters stay Python**, run through the `--*-cmd` seams
   (`claude_usage.py`, `codex_meter.py`, `opencode_go.py`, `model_chain.py`,
   `cost_model.py`, `dashboard.py`). Recommend yes: porting them is a step.
3. **Claude: one process per turn** (`--resume`) over a held-open session:
   reply matching is structural and the `/context` pauses go; each turn
   rereads its context. Recommend per turn.
4. **Message delivery.** Inbox, read-as-ack, turn-boundary delivery and
   `--interrupt` now; hook and held-open stdin behind probes. Recommend yes,
   with the model before slice 3.
5. **Test builds.** `HOST_ONLY_COMPATIBLE` drops the foreman C++ tests from
   the sanitizer and coverage builds (`test/qemu/host_only.bzl:17-22`). Drop
   it from them. Unchecked: how the diff-coverage tool (F313) treats `tools/`.
   Recommend yes.
