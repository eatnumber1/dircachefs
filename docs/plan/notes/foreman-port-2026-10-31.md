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
outbox (`formal/README-foreman.md:274`). Missing: the rest of this note.

## 1. What survives

`problems.md:59-60` and `docs/plan/followups.tsv` name the same 12 rows. I add
**F194** (a run is detached, its end resumes the launcher) and **F218 part 1**
(gating checks run from main in `<lane>.gate`). I read "the F218 self-check" of
the deletions as part 2, the checker-changes-alone rule; unverified. F248 is in
section 4, F260 in the second table. "Python today" says whether a C++ test
ports a behavior or adds one.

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
| Run containment (F293, `a3271027`): every run on every backend needs the main checkout clean before (else refused, with the listing) and after (else it fails, naming the files; a git that fails is never clean); a write run's opencode edit rules are `{"*": "allow", "/**": "deny", "../**": "deny"}` (the live probe of opencode 2.1.2 matched an in-lane file by its relative path); a write run whose brief names an absolute path strictly inside the main checkout, outside `<main>/lanes/` and the approved trees, is refused (exit 2) before anything starts | `foreman.py` (F293 commit) | owned by the launching slice, with foreman-7's `lane_sandbox` wrap (workers and sessions run inside the sandbox, main and the main repo's `.git` read-only, merges and keep-ref fetches through one host-side runner) |

## 2. What is dead

The foreman files hold none of the deleted items (grepped for `MAX_UNVERIFIED`,
`MAIN_LEDGER`, large tier, review findings, model coverage, regime, F307, F308,
F312, F314 to F316); only a comment names F218 (`foreman.py:3359`). D2 is done:
`record_ledger_row` (`:1198-1220`) writes the dashboard ledger
(`dashboard_base.py:49`). Dropped otherwise:

- Replaced in C++: `RunJournal` (`:2023-2176`), `start_child` and the stop
  handlers (`:2178-2276`), the `--detach` re-exec (`:4500-4514`), the branch
  reset (`:1399-1420`). Dead: `DEFAULT_FOREMAN_BASE` (`:115-118`), the
  scratchpad default (`main-handoff-2026-10-30.md:72`).
- OpenRouter: kept (decision 1): the meter, price cap and `--allow-expensive`
  (`:3847-3884`, `:4073-4096`, `:4636`) port in slice 5, because the model
  chains still list it.
- The `/context` and `/compact` pauses (`:4318-4362`, `:2279-2479`) if claude
  runs a process per turn (decision 3); `--autocompact` stays (`:1896`).
- `foreman_session.py` and the per-route lock of `wake_orchestrator.py`
  (`:208-217`); its `claude-code` route (`:116-125`) stays as a transport.

## 3. Port order

The production path: refusals, claim and preflight, run directory, owner,
worker turn, history check, reviews and fixes, summary and ledger row, notice
to the launcher, release. Each slice names its step
([design note path](/docs/rules/process/design-note-path.md)).

| Slice | Step | Behavior | Tests (failing first) |
|---|---|---|---|
| 1 | worker turn to ledger row, opencode | `--single` and `--read-only`: `summary.md`, `tokens.json`, `report.md`, ledger row (shell out to `dashboard_lanes.py`), refresh; history check (gate checkout, `commit_subjects.sh`, `test_first_tool` via `ProcessRunner`); no commit = failed (F203); F243; F260; F142, F274, F66 | fake opencode as `foreman_owner_backend_test.cc`; real git repos as `foreman_preflight_test.cc`; a branch that edits `test_first.cc` |
| 2 | worker turn, claude | `ClaudeBackend`: flags (F130), stream-json to `TurnResult`, denial kills the child (`:2364-2373`), one process per turn (F86), F272 text from a data file | fake claude over `testdata/claude_session_excerpt.jsonl`, `claude_denial_then_alternate.jsonl`, an extra turn |
| 3 | notice to the launcher | the session and inbox of section 4; the owner's end enqueues | model first; a fake CLI blocked mid-turn while a second sender returns |
| 4 | reviews and fixes | model first (`Reserve` allows each role once, `formal/foreman.tla:90`); roles per round; F205 caps; diff to a file (F166); history into the fix prompt; F181 pause | scripted verdicts; a 30-file diff stays under the bound |
| 5 | dispatch refusals | meters via the `--*-cmd` seams, Go cap, reserve, deciding entry, paid refusal, OpenRouter meter and price cap | fake meter commands; a refusal leaves no directory |
| 6 | agy | `AgyBackend`, F27 | `testdata/gemini_worker_excerpt.jsonl` plus a `RESOURCE_EXHAUSTED` line |
| 7 | delete | `foreman.py`, `foreman_session.py`, the freeze rule | `repo_shape` |

Every test is a `qemu_cc_test`
([tests in QEMU](/docs/rules/style/tests-in-qemu.md)); one that needs neither
root nor the kernel says so and cites
[cheapest environment](/docs/rules/process/cheapest-environment.md). The
foreman tests on main are host `cc_test`s with `HOST_ONLY_COMPATIBLE`
(`tools/agents/BUILD.bazel:1160-1166`), against `test/qemu/host_only.bzl:13-14`;
moving them is not part of this port.

**Risks.** The owner reads a turn's output after the child exits
(`foreman_owner.cc:343`); the denial stop needs a line reader in the loop. A
stop signals the group (`foreman_owner.cc:435-444`); descendants that leave it
survive (`README-foreman.md:313-314`). The opencode-go job cap counts foremen
in `/proc` (`running_go_jobs`, `foreman.py:1597-1624`); C++ owners must be
countable too.

## 4. A message must not wait behind a running turn

**The failure.** `foreman_session.py` `turn` holds `flock(LOCK_EX)` on
`STATE.lock` (`:48-49`) across the whole CLI turn (`:132-139`), hours when it
waits on a long Bazel run. Every other sender blocks in `flock(2)` with no
timeout: Main relaying russ's message, and each run's end wake
(`foreman.py:1727-1730`), whose run then keeps its lane claim. A message
reaches the pending file only after the lock is held (`:90-106`), so a blocked
one is in no durable place (`main-handoff-2026-10-30.md:91-93`). Pending is
cleared (`:177-188`) when the turn has no error, exit status 0 and no failure
event in the stream; that is not the model having read the message.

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
  is redelivered at restart: at-least-once with ids, which
  `tools/agents/README.md:1773-1776` accepts.
- **During a turn** a message waits for the turn boundary. Faster paths, none
  relied on until probed with the real CLI, which this note did not run:
  `foreman send --interrupt` sends SIGINT (code.claude.com/docs/en/headless,
  section "Stop a run with SIGTERM": "To end the turn instead, send SIGINT";
  its effect on a running tool: unverified); a PostToolUse hook prints the
  inbox as `additionalContext`, as a repo hook does for the orchestrator
  (`tools/agents/README.md:118-123`; under `claude -p`: unverified); a
  held-open stdin (a subagent's reading of code.claude.com/docs/en/cli-reference
  said a message queued when `--max-turns` ends a turn "stays queued"; that
  quote is not on the headless page and I did not check the reference
  myself: unverified).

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
- **Attended mode** (russ, 2026-10-31, asked whether messages to a foreman
  are blocked while he is attached: no). When russ is attached to a foreman's
  session interactively (`claude --resume`), no background turn runs on it
  (one driver at a time), but messages are not blocked: they land in the inbox
  and are delivered into the attended session at its turn boundaries (a hook
  that adds the new inbox messages as context at each prompt or tool call),
  with read as the acknowledgement. The model gets a driver
  `{background, attended, none}`; `EnqueueNeverBlocks` holds in every mode;
  `EveryMessageAcknowledged` holds under the attended driver too; and no two
  drivers at once, with a known-bug cell for a background turn started during
  attended mode (the attach must take the turn lock, or the background turn
  must refuse while it is held). Slice 3 builds it with the rest of the
  delivery. Whether a `--resume` hook can add inbox context is a probe against
  the live CLI: unverified until then.
- Stale anyway: one `Reserve` per role, no failed `Final`, `turn_failed`,
  `no_job_complete` (`README-foreman.md:232-236`, `:295-305`), F181, F203.

The model and its trace spec come first
([model everything](/docs/rules/process/formal-model-everything.md)); not here.

## 5. Decisions

Made by Main, under russ's 2026-10-30 principles, after reviewing this note;
decision 1 rests on the chains evidence.

1. **Backends.** Claude and opencode first, agy last. OpenRouter is **kept**:
   `~/.config/dcfs/model_chains.toml` still lists
   `openrouter/deepseek/deepseek-v4-pro` as a fallback, including in the
   deciding-review chain (lines 97, 118, 182), and its meter and price cap guard
   paid credit. Its meter, price cap and `--allow-expensive` port in slice 5.
   Drop them only if the chains stop using OpenRouter.
2. **Meters** (`claude_usage.py`, `codex_meter.py`, `opencode_go.py`,
   `model_chain.py`, `cost_model.py`, `dashboard.py`) stay Python behind the
   `--*-cmd` seams for F108, and a follow-up row ports them after slice 7: the
   intent is to move off Python, so this is not for good.
3. **Claude: one process per turn** (`--resume`) over a held-open session:
   yes. Reply matching is structural and the `/context` pauses go; each turn
   rereads its context.
4. **Message delivery.** The inbox, read as the acknowledgement, delivery at
   turn boundaries and `--interrupt`: yes. The hook and held-open stdin wait
   behind probes. The delivery model comes before slice 3.

## 6. Slice 1 as built (F108, 2026-10-31)

`foreman launch --mode=orchestrator|single|read-only` (default `orchestrator`;
`turns` is the stage-4a lifecycle the formal journals use) runs the opencode
worker turn to the ledger row. Where it is not the Python:

- **History check in every write run.** `foreman.py` checks the history in
  orchestrator mode only (`:3749-3755`); the table of section 3 puts it in
  slice 1, whose modes are `--single` and `--read-only`, so a single run
  checks too. `--no_history_check` still requires a commit (F203).
- **A failed history check fails the run** after the review: there is no fix
  round before slice 4.
- **Tokens from the stream.** `foreman.py` reads them from
  `opencode session export`, a second child of the role; the C++ sums the
  `step_finish` events and leaves a figure unknown when a step started and did
  not finish.
- **No quota section** in `summary.md`, no `usage.before/after`: the meters are
  slice 5.
- **The worker prompt** has F66 and the coder checklist, not the path
  preamble and `bash_guard`'s rule text (slice 2 reads those from a data file).
- **F274 is a pattern on the command text** (`*.cache/bazel*`,
  `*bazel-testlogs*`): a command that reaches the cache without naming it is
  `bash_guard`'s on the claude backend.
- A failed run records no `complete` and no `release` (`foreman.py`'s), and
  `RunOwner` returns the reason; the notice to the launcher is slice 3.
- **The gate checkout is released when the run ends** (`foreman.py`): the
  hook is `Wrapup::ReleaseGate`, from `Owner::End` and `Owner::Run`.
- **The opencode `bash` permission map (F274) is unverified** against a live
  binary: the docs were unreachable in the only probe, so the test checks
  the generated string only.

