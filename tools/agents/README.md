<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Agent tools

Harness tools for the orchestrators that drive dcfs development. They are not
part of dcfs: nothing in the dcfs build or tests depends on them.

## cold_boot_test

The host-only `//tools/agents:cold_boot_test` clones checked-in HEAD with
`git clone --no-hardlinks`, sets an empty HOME and traces Python opens with
`strace`. Git, strace and Python 3 with `tomllib` must be on the host's
`/usr/bin:/bin` PATH. The workspace anchor follows `dashboard_docs_test.py`;
the test is uncached because its input is the git HEAD, not just runfiles.
Scratch clones and trace logs live under the lane's `.review/` and are
removed when the test ends.

`cold_boot_test.py:LANDED_SLICES` enables the supplied state-move checks.
Add each slice there in the commit that supplies its files. Slice 3 checks
every effort's nonempty `briefs/` and that no `handoff.md` is checked in
(handoffs stay private, russ 2026-11-04); slice 4 checks checked-in
chains and pools, then runs `model_chain.py show` and `pick dcfs-mechanical`
without config overrides; slice 5 checks `tools/agents/cron.tsv`. Missing
paths name their creating slice. No cron is installed on the host and no
foreman or model session is started.

The manual `//tools/agents:cold_boot_test_all` sets
`COLD_BOOT_EXPECT_ALL=1` and runs all checks, stopping at the first missing
path. The same environment variable enables all checks on the default
target. Clone, empty-HOME and tracing probes always run, including a real
config-free `model_chain.py foreman-args` call and a sentinel read that must
be caught by the old-HOME filter. Clone and new-HOME paths are allowed even
when `.review/` itself is under the caller's HOME;
system libraries are not filtered. The filter checks attempted and resolved
`openat` paths, not all possible filesystem syscalls.

## live_briefs

`//tools/agents:live_briefs` lists cited live briefs by effort, with the open
follow-up or unmerged branch that keeps each live; `--copy` copies sanitized
briefs without deleting the local originals. Handoffs are read as local
selection input only and never copied: they stay private (russ, 2026-11-04).

Use `--repo DIR --prompts-dir DIR --handoffs-dir DIR` for a supplied snapshot;
defaults are the current checkout, `~/.cache/dcfs/foreman-prompts` and
`~/.cache/dcfs`. `--base` defaults to `origin/main`; selection never fetches.
The effort ownership table and `docs/plan/efforts/live-brief-jobs.tsv` supply
explicit job aliases for standing and named slice briefs. Other candidates
must be cited by an effort index or its handoff (including prompt-to-prompt
citations). Archived keep/backup refs do not prove a job unmerged. Missing
refs cannot prove liveness; an open owned follow-up can. Inputs outside the
supplied prompts directory are never followed. A snapshot lacking a named
brief cannot restore that brief; the live list describes available inputs.

Copying replaces private home paths with `$REPO`, `$LOCAL_CACHE` or
`$LOCAL_PATH`, omits credential/email/blind-key lines, and keeps every other
byte, inside a fenced block longer than any backtick run it holds. Keyword and
removal locations go to stderr without credential values; review those hits
before committing.
Existing different destinations are refused. Empty efforts get `.gitkeep`.
Tests: `live_briefs_test.py:LiveBriefsTest` uses
real Git ancestry, preserves uncited history and source files, and checks
redaction. The Git mechanism is the same ancestry check used by `land.py`,
not timestamp or commit-subject guessing.

## gemini_watchdog

A liveness monitor for subagents of the Antigravity/Gemini harness. It reads
the harness's transcript directory (default `~/.gemini/antigravity-cli/brain`),
detects subagents that are running, idle, stalled or failed, and writes a
Markdown status dashboard. It is not used with Claude Code: the Claude harness
notifies the orchestrator when an agent finishes, so there is nothing to poll.

Run it with Bazel:

```
bazel run //tools/agents:gemini_watchdog -- --parent-id ID --active-ids A,B
```

- `--parent-id ID` (required): conversation ID of the orchestrator.
- `--active-ids A,B`: comma-separated IDs of the subagents to monitor. When
  omitted, subagents are discovered from the parent transcript.
- `--status-file PATH`: where the dashboard is written. Default
  `$XDG_RUNTIME_DIR/dcfs_agent_status.md`, or the tmp dir if `XDG_RUNTIME_DIR`
  is unset.
- `--interval SEC`: polling interval in daemon mode (default 5).
- `--stall-threshold SEC`: seconds without transcript progress before a
  subagent is reported stalled (default 600).
- `--once`: write one dashboard and exit.
- `--brain-dir PATH`: the harness transcript directory.

The monitor runs only while an orchestrator of that harness is working
unattended. Stop it when that orchestrator stops; a leftover daemon keeps
writing a stale dashboard.

It polls on a timer, as `docs/style.md` 1.11 allows when nothing can signal:
a stall is the absence of activity in the harness's transcript files, which
no event reports. The `--interval` bounds how stale the status file may be.

## claude_usage

Prints the usage panel of Claude Code's `/usage` command as plain text. It
starts an interactive `claude` in a pseudo-terminal, sends `/usage`, keeps the
panel and exits.

Run it with a logged-in `claude` on the `PATH`:

```
python3 -I tools/agents/claude_usage.py
```

`--cwd DIR` picks the directory claude runs in (default: `HOME`, as foreman
runs the tool from lanes that claude has not been told to trust). That
directory must already be one claude trusts, so that no trust dialog appears.

- It prints the panel's lines, one per line, with runs of spaces collapsed.
- Claude Code 2.1.309 spaces the panel with cursor-column moves (`ESC [ n G`)
  as well as cursor-forward moves (`ESC [ n C`); both become spaces
  (`testdata/claude_usage_2_1_309.txt` is that CLI's own output).
- The same CLI version later changed the panel: it opens with a "Session" block
  of costs and has no "Current session" line. The panel then starts at
  "Current week (all models)" (`testdata/claude_usage_2_1_309_b.txt`).
- The figures are approximate: they count this machine's local sessions only,
  not the account's usage elsewhere.
- Each reader takes a blocking exclusive `flock` on
  `~/.cache/dcfs/claude-usage.lock`, before starting the interactive CLI and
  through normal cleanup's kill, reap and PTY close. An external SIGKILL
  skips cleanup and releases the lock; child termination on PTY hangup is
  unverified, including after a dashboard outer timeout (F120). Never delete
  that file while readers may run: its inode is the shared lock identity.
  This uses the same Python/Linux advisory primitive as the dashboard lock,
  not a service or a retry. Python's `fcntl.flock` API documentation points
  to [flock(2)](https://man7.org/linux/man-pages/man2/flock.2.html).
- It exits 1 when the panel does not complete within its own 60 s deadline,
  counted from the `/usage` command: `usage panel not found after N s` when no
  panel header was drawn, `usage panel incomplete after N s` when the header
  was drawn but no footer after it; both say what the screen ended with (or
  that nothing was drawn). Lock or I/O failures
  also exit 1; none is an empty quota. Foreman has no outer meter deadline,
  so healthy queued readers can wait. An external `timeout` includes queue
  time and may still abort a queued read. Other callers with outer deadlines
  retain that limitation: `dashboard.py` and `dashboard_lanes.py` still bound
  the whole call. This is deferred integration work, tracked as F120 in
  `docs/plan/followups/`, after the current dashboard work; neither caller
  is changed here. The collision explanation for F104 is a hypothesis;
  serialization prevents overlap but does not establish the incident's cause.
- Screen parsing, lock lifetime, failures and concurrent readers are tested
  (`//tools/agents:claude_usage_test`, with synthetic panels and fake PTY
  operations in separate processes); no logged-in CLI is needed. The
  `py_binary` target
  `//tools/agents:claude_usage` runs the tool through Bazel too.

Python's [open documentation](https://docs.python.org/3/library/functions.html#open)
says newly created files are non-inheritable (the PEP 446 default). No explicit
CLOEXEC flag is needed. Tests check the actual lock descriptor's flag, but
their PTY fork/reap operations are fakes: they do not prove real fork/exec
inheritance or real CLI cleanup. A child stuck in kernel exit/reaping can
hold the lock indefinitely; other readers then wait without a queue deadline.

The lock wait is an unbounded event wait, as `docs/style.md` 1.11 allows.
Only the PTY reads carry deadlines: 20 s for the prompt, a 1.0 s gap before
sending input, and 60 s for the panel from the `/usage` command. The PTY has no
event for "the panel has drawn" or "the prompt is up", so those reads poll
until a deadline.

## dashboard_lanes

Keeps the "lanes" table and "Code size" panel of the dashboard current.
Claude Code hooks call it with the hook's JSON on stdin; it records which
subagents run on which lane, computes code size (SLOC) over the main checkout,
and writes the dashboard files. Everything is event-driven except the meter
reading, an approved timer exception: nothing polls. A reading is the main
session's Stop hook launching `dashboard_lanes.py quota` (through
`quota_reading.py`) when the last was an hour ago, and the
timer run of `dcfs-dashboard-refresh.service` (`ExecStartPre`, every 15
minutes, so `dashboard.py refresh` folds the reading into `pools_history.json`
before admission is asked), which needs no session to stop: with every
coordinator deferred no session would. `dashboard.py refresh --read-meters` is
not the Claude reading; it reads the provider balances.

After each refresh (`dashboard_lanes.py sweep-deferred`, the unit's
`ExecStartPost`), `STATE.deferred` files in `~/.cache/dcfs/` (a coordinator
whose batch admission refused, `foreman_session.py`) are swept: if the Claude
meter was read lately, each deferred coordinator gets a call of
`foreman_session.py STATE` with no message, whose drainer asks admission again;
if it was not (the read failed or the week row was refused), nothing is swept
and `deferred_stalled.json` in the dashboard directory names the coordinators
and the reason `reader failed`. `liveness_stall` does not read that notice yet
(follow-up row F750); until it does, nobody is told. Admission fails closed,
deciding turns included, on a reading over a day old, so a meter that fails
for a day defers every Claude coordinator. A refresh that fails skips the unit's
`ExecStartPost`, so a failed refresh sweeps nothing and writes no notice
(F750). A later reading clears it.

Subcommands (the hooks read JSON from stdin; every subcommand exits 0
except `console-balance`, `effort-report` and `f-number rows`, which return
their own exit codes):

- `post-agent` (PostToolUse, matcher `Agent`): records a launched background
  agent (`status` `async_launched`) with its lane (the first
  `dircachefs/lanes/lane-N` in the prompt, or the old
  `dircachefs-lanes/lane-N`), model (`tool_input.model`, else
  `resolvedModel`, else the `model:` of `.claude/agents/<type>.md`) and effort
  (`tool_input.effort`, else that file's `effort:`); a foreground agent
  records nothing. Calls made by a subagent (the input has `agent_id`) are
  ignored. It prints the clerk ask as `additionalContext` when the queue
  holds 5 items, nothing else.
- `post-message` (PostToolUse, matcher `SendMessage`): when `tool_input.to`
  names a finished agent, moves it back to running (the orchestrator resumed
  it) and regenerates, printing the clerk ask as `additionalContext` when the
  queue holds 5 items; any other target prints nothing. Calls made by a
  subagent are ignored.
- `subagent-stop` (SubagentStop): removes the agent (keeping its record in
  `finished.json`, the most recent 50, so `post-message` can resume it),
  regenerates, prints nothing.
- `stop` (the main session's Stop): regenerates lanes and, when main's HEAD
  differs from the last recorded HEAD, regenerates `sloc.json` and
  `plan.json`; launches the detached `quota` reader at most once per hour;
  launches the detached `ci` reader once when `origin/main` differs from
  `ci.read_sha` or `ci.json` has a run that is `in_progress` or `queued`
  (recording `origin/main` in `ci.read_sha`). It never blocks, since a block
  forces an extra turn (30 or more on 2026-10-18). It also launches the
  `orchestrator-session` command, detached, with the
  event's `session_id` and `transcript_path` (not for a subagent's stop or a
  session whose `cwd` is a lane, which is foreman's and has its row from
  foreman). A real orchestrator transcript is over 100 MB
  and takes 13 to 19 s to read here, longer than the hook's 10 s, so the hook
  reads none of it. The command reads from the byte where it last stopped (kept
  per session in `orchestrator_sessions.json`; an unfinished last line waits;
  a transcript shorter than the position is read afresh) and sums each message
  once, by its last usage block, on the UTC day of its timestamp. It keeps a
  dispatch-ledger row per session and day (`id` `orch-SESSION8-YYYYMMDD`,
  `agent` and `task_class` `orchestrator`, `step` `orchestrator`), written
  under the dashboard lock only when it changed, and sets only the columns it
  fills, so a verdict written by hand stays. The first read of a long session
  is the slow one, a later one reads what the last turn added. The tokens put
  the session in the week it was spent in (`quota_share.py` shares a week's
  meter peak among every row of the week), so the steps' shares are no longer
  inflated by it.
  For a clerk ask (below) and for a chore done by hand a second time it prints a
  `systemMessage`, which the user sees and which forces no turn; it prints
  nothing when `stop_hook_active` is true or the caller is a subagent. The
  chore nudge, `second manual <class> today: mechanize it`, is printed once
  a day for a class in `CHORE_MECHANISMS` (`clerk`, `merge`, `lane-setup`,
  `quota`) with two or more ledger rows dispatched that day (UTC) while the
  file that mechanizes the class (a skill under `.claude/skills/` or a script
  under `tools/agents/`, named as its plan entry names it) is missing from
  the main checkout. The map and the files are the whole answer to "has a
  script or skill": a skill that lands, or is deleted, changes the nudge with
  no edit to the hook. Classes not in the map (`implementation`, `review`,
  ...) never nudge. Only the clerk's rows get their class from the
  hook; record a hand-run chore with `ledger add task_class=<class>`. To
  cover a new chore, add it to the map.
- `show`: prints the table.
- `quota`: runs the usage meters (claude_usage.py, agy /usage,
  codex_meter.py --json and opencode_go.py), writes `quota.json`, appends
  Claude week to `budget.json`, and refreshes `ci.json`.
- `plan`: regenerates `plan.json`, the plan census, from `docs/plan` in the
  main checkout, whether or not main moved (`stop` does it when main's HEAD
  differs from `plan.head`). A row is
  `{"step", "phase", "title", "state", "evidence"}`: one for each phase in the
  README's phase table, then one for each `## N.M` heading of
  `docs/plan/phases/*.md` (a step's first heading counts; `###` sub-sections
  are no step). The plan is prose, so the state is read from its status words:
  for a step, the heading's parenthesis; for a
  phase, the words before the first parenthesis of its table row. `dropped` and
  `parked` win; `done` or `merged` together with `queued`, `started` or
  `in progress` is `in_progress` (slices); else `in_progress`, `done` and
  `queued` in that order (`not started` counts as queued), and `open` when no
  word is found. `log.md` marks an `open` or `queued` step `done` when it has a
  line of the step, up to three words, then "merged"; a longer gap is a
  sentence about several steps and counts for none. The evidence is the first
  commit hash or `A..B` range in the status words (seven to forty hex digits
  with a digit and a letter, so that a number is no hash), else the hash on the
  step's last merge line of `log.md`, else `file:line` of the heading or table
  row. A missing `README.md`, `log.md` or phase file is reported on stderr and
  leaves `plan.json` as it was; a checkout with no `docs/plan/phases` writes
  nothing.
- `ci`: runs `gh run list --repo eatnumber1/dircachefs --limit 12` and
  writes `ci.json`: a list of `{"run", "workflow", "commit", "result",
  "trigger", "started"}` (`commit` the first 8 hex digits of `headSha`;
  `result` the conclusion, or the status while a run is unfinished). A
  failing `gh` prints one line on stderr naming the command and keeps the
  previous `ci.json`.
- `lane-state LANE STATE [NOTE]` / `lane-state LANE clear`: sets or clears a
  manual lane state override (e.g. `lane-state lane-2 paused "quota"` or
  `lane-state lane-1 waiting "review Sunday"`), stored in `lane_states.json`.
  The row shows the override state and note (in the agent column) instead of
  idle or running, until cleared or a new agent is dispatched to that lane.
- `ledger add [ID] field=value ...`: appends a row to the dispatch ledger
  for an unhooked job (an agy/Gemini job; model suffix sets effort, tokens
  blank, notes for quota delta).
- `ledger set ID field=value ...`: fills or updates outcome fields in the
  dispatch ledger at merge time.
- `clerk-queue add TEXT...`: appends TEXT (joined by spaces, a newline counts
  as a space) as one numbered item of the bookkeeping clerk queue,
  `clerk_queue.md`. It prints nothing; empty text is a usage error.
- `clerk-queue drain`: prints the clerk brief for the queue (the header
  `Bookkeeping clerk batch (orchestrator's queue):`, one numbered line per
  item, then the closing line that tells the clerk what to edit, how to commit
  on main, and what to report), removes the queue, and writes
  `clerk_queue.dispatched`. An empty queue prints nothing and changes nothing.
  The orchestrator pastes the brief into one `dcfs-mechanical` dispatch
  (effort low).
- `meter-reset POOL BY WHY...`: records that POOL's meter was reset now,
  by BY, for WHY, in `meter_resets.json` (F1057). A reset token zeroes a
  week without moving its reset time, so the week check refuses the fall
  as a misread; after a recorded reset it measures the fall only from the
  readings since, on the quota.json path and the pools path alike. Run it
  after the token is used, never before: the first reading after a record
  has no peak to be measured against and is taken at any value, so a
  record made early lets a misread in, and a stale reading dated after the
  record becomes the peak. POOL must be a name of `POOL_ORDER`, such as
  `Claude week`; any other is refused and nothing is written. An
  unreadable record excuses nothing, deletes no budget row, and is named
  on stderr, as is each unusable entry (by index); `meter-reset` refuses
  to add to it and leaves it for repair by hand. Main or russ runs it.
- `console-balance read|audit ARGS...`: runs `console_balance.py` with ARGS
  and exits with its code (as do `effort-report` and `f-number rows`; all
  other subcommands exit 0), so the hand audit
  the API credit's refusal asks for runs through Bazel without a binary of
  its own (the Python freeze, F1218):
  `bazel run //tools/agents:dashboard_lanes -- console-balance audit`.
- `f-number allocate TEXT...`: takes the next free F number and prints it
  (`F<n>`). In use are the row ids of `docs/plan/followups/` on main (its
  file names, listed with `git ls-tree` in `DCFS_MAIN_REPO`), the `F<n>`
  step label of every commit subject on main (`process: F258: ...`), every
  number this command issued (`f_numbers.issued`), every `F<n>` in a
  queued clerk item or in the last drained brief (`clerk_brief.last.md`) and
  every `step-F<n>*` branch of the main repository and of each clone under
  `lanes/lane-*` (a lane directory with no `.git` is skipped; a lane whose
  git fails refuses to allocate). In the same locked call it records the
  number in `f_numbers.issued`, so a number stays taken for good. It queues
  no clerk item: the row lands with the author's branch, and `land` refuses
  a new followups row whose number is not in `f_numbers.issued` (a missing or
  unreadable register is a refusal that names it) (F524); two branches that
  took one number add one file twice, which the rebase stops on. The
  register is a file of this host's dashboard, not of the repository:
  recording each issue in the repo would need a land per number, every lane
  runs on this host, and repo_shape, running in a sandbox, cannot
  read it, so land is where it is checked. A second host would need the repo
  route. `clerk-queue drain` skips, and when nothing else is queued silently
  removes, an old `add row F<n>` item whose id main has. A git failure of
  the main repository refuses to allocate. Empty text or a flag-looking word
  is a usage error. Briefs and workers take F numbers only from this
  command. The check is of the host's register, not of who was issued which
  number: the TEXT is not kept (F524, Left).
- `f-number check F<n>`: prints `issued` when the number is F260 (issued by
  hand before the file existed), is in
  `f_numbers.issued`, a followups row on main or a commit subject on main,
  else `unissued` (a branch alone does not count). foreman runs it on the
  digits after the first F of the step label and refuses a dispatch (exit 2,
  nothing started) with `unissued`, or with no answer; a label with no F
  number is not checked.
- `f-number rows LANE`: the followups rows LANE's HEAD adds over its
  `origin/main`, checked against `f_numbers.issued` as land checks them, so
  an author finds a hand-picked number in the lane (F1413). It answers the
  coder checklist's question on followups numbers until F1415's gate lands.
  Exit 0 when every new row is issued or there is none, 1 naming each
  unissued row file, 2 `no answer` when a new row meets a missing or
  unreadable register (as in CI), git fails, or HEAD has no rows. Bad usage
  exits 2 with the usage line. No new rows wins over a missing register,
  but an empty HEAD listing never passes
  (`tools/agents/dashboard_lanes_test.py:FNumberRowsTest`). It reads only,
  so it takes no lock.

The clerk rule: `stop` asks for a clerk when the queue is non-empty and either
no agent is running or the queue holds 5 items (`CLERK_BATCH`), and the ask
names the count and the drain command. It does not ask while
`clerk_queue.dispatched` exists; a `dcfs-mechanical` agent stopping (the
SubagentStop hook) removes that marker. `stop` nags with the ask (a
`systemMessage`, never a block); `post-agent` and `post-message` add it to
their `additionalContext` at 5 items only.

The table has an orchestrator row and one row per `lane-N` under
`~/Sources/dircachefs/lanes/`. A lane with recorded agents shows the step
(the branch name minus a leading `step-`; the first agent's description on a
detached HEAD) and `running`. Its agent type, model and effort are each the
values of every agent on the lane joined by `, ` in launch order (e.g.
`dcfs-reviewer, dcfs-style-reviewer` / `opus, sonnet` / `high, medium`); when
an agent stops, the row shows the rest. An `agy` process whose working
directory is the lane adds `agy` (plus `, read-only` with `--mode plan`,
plus `, sandboxed` only with `--sandbox`) to those lists, with its `--model`
(a trailing `-low|-medium|-high` moved to the effort column). A lane with an
`agy` process and no agent shows just that. An override (`lane-state`) displays
its state and note instead of idle or running. Otherwise the lane is `idle`.

The code size panel counts non-blank, non-comment lines over `git ls-files`
of the main checkout (`$DCFS_MAIN_REPO` or `~/Sources/dircachefs`), outputting
`{"area", "language", "sloc"}` rows to `sloc.json`:
- Areas: `prod` (`dcfs/` except `dcfs/testonly/` and `*_test.*`), `test`
  (those exceptions plus `test/`), `model` (`formal/`), and `tools`
  (everything else).
- Languages by extension: `.cc`/`.h` (C++), `.c` (C), `.sh` and
  `test/qemu/guest/init` (shell), `.py` (Python), `.bzl` and
  `BUILD`/`BUILD.*`/`MODULE.bazel` (Starlark), `.tla` (TLA+), `.query`
  (clang-query); other files are skipped.
- Comments: `//` and `/* ... */` blocks for C, C++ and clang-query; `\*`
  and `(* ... *)` blocks for TLA+; `#` for the rest.
- Output order: areas `prod`, `test`, `model`, `tools`, each with languages
  ordered by size descending, followed by four `all` summary rows for the
  areas.

The dispatch ledger (`dispatch_ledger.tsv` in the dashboard directory,
`~/.cache/dcfs-dashboard/` by default; local state, never a file of the main
checkout, so no tool dirties it) records every agent job so its model and
effort can later be judged empirically against its outcome, deciding which
effort and model suits each task class. It is tab-separated with the header:

```text
id	dispatched	step	task_class	agent	model	effort	tokens	duration_s	rounds	blockers	shoulds	nits	escapes	verdict	notes	input_tokens	output_tokens	cache_read_tokens	cache_creation_tokens
```

- Fields recorded at dispatch:
  - `id`: the agent ID once known, or a generated unique ID.
  - `dispatched`: ISO-8601 UTC timestamp of dispatch.
  - `step`: step name from the lane's branch or agent description.
  - `task_class`: task category derived from agent type (`dcfs-mechanical` ->
    `mechanical`, `dcfs-implementer` -> `implementation`, `dcfs-investigator` ->
    `investigation`, `dcfs-protocol` -> `protocol`, `dcfs-reviewer` ->
    `review`, `dcfs-style-reviewer` -> `style-review`), overridable later.
    A `dcfs-mechanical` dispatch whose prompt is a drained clerk brief is
    `clerk`.
  - `agent`: agent type name (or `agy` for orchestrator-added jobs).
  - `model`: resolved model name.
  - `effort`: resolved effort level.
- Fields filled on completion (SubagentStop; the PostToolUse hook of a
  background launch fires at dispatch, before the agent has spent anything):
  - `input_tokens`, `output_tokens`, `cache_read_tokens`,
    `cache_creation_tokens` (the last four columns): summed from the
    `message.usage` blocks of the agent's own transcript, whose path the hook
    input gives as `agent_transcript_path`. Streaming writes one transcript
    line per content block with the message's usage repeated, so a message
    counts once, by its last block.
  - `tokens`: the total of those four; blank when the transcript is missing,
    has a malformed line or has no usage block (the reason goes to stderr and
    the hook still succeeds). A `tokens` or `total_tokens` in the hook input,
    if one ever appears, wins.
  - `duration_s`: the run duration, from `duration_s` in the hook input if
    present, else the transcript's last minus first `timestamp`.
  - `dashboard_lanes.py ledger backfill-tokens` fills the same fields for rows
    whose `tokens` is empty, finding `agent-<id>.jsonl` under
    `~/.claude/projects/*/*/subagents/`, and prints how many rows it filled.
  - `dashboard_lanes.py ledger by-parent [STEP]` prints a TSV per step: its own
    tokens (rows with no `parent=` token), the tokens of foreman rows
    delegated by it (`parent=STEP`), the number of those rows and the
    delegated share. The share is of tokens, not of cost: own rows are
    mostly Claude's and delegated rows Gemini's, which are priced
    differently; the report does not split by the agent column. With STEP
    only that step is listed
    (all zero if it has no rows). Compare steps with and without delegation.
  - `dashboard_lanes.py ledger restore-missing [--since ISO]` rebuilds rows
    lost from the ledger (for example by a `git reset --hard` over
    uncommitted hook rows): every `agent-<id>.meta.json` under the same
    directories with no row gets one, from the meta's `agentType` and
    `description` and the transcript's first timestamp and model, token
    columns and duration; `--since` skips agents dispatched earlier. Rows
    are inserted in dispatch-time order, existing rows are untouched, and a
    second run adds nothing.
- Outcome fields filled at merge time:
  - `rounds`: number of review rounds or revisions.
  - `blockers`: count of blocking review issues.
  - `shoulds`: count of non-blocking should-fix review issues.
  - `nits`: count of nit comments.
  - `escapes`: defects or missed requirements that escaped into the tree.
  - `verdict`: final outcome (`accepted`, `abandoned`, etc.).
  - `notes`: notes, including quota deltas for agy jobs or merge observations.

Outcome fields are filled at merge time using:

```bash
python3 -I tools/agents/dashboard_lanes.py ledger set ID field=value ...
```

For unhooked jobs (such as Gemini jobs through `agy`), a row is appended with:

```bash
python3 -I tools/agents/dashboard_lanes.py ledger add [ID] field=value ...
```

A failure to write the ledger never fails a hook (exits 0 with at most one
stderr line).

The `quota` command runs the external usage meters for Claude Code, `agy`,
ChatGPT Plus and OpenCode Go: `claude_usage.py`, `codex_meter.py --json` and
`opencode_go.py` in the main checkout (90 s timeout each) and
`agy -p /usage` (120 s timeout). It records pool limits and reset timestamps
in `quota.json`, and appends the Claude week usage entry to `budget.json`.
The `stop` hook launches the detached `quota` reader in the background at most
once per hour when checking for dashboard changes. This is an approved timer
exception (approved by russ, 2026-10-17: credits are spent out of band, so the
meters can only be known by reading them). If a meter fails or times out,
previous rows are kept and the failure is reported to stderr.

State is in `$DCFS_DASHBOARD_DIR` (default `~/.cache/dcfs-dashboard/`):
`running.json`, `finished.json`, `lanes.json`, `lane_states.json`,
`sloc.json`, `sloc.head`, `quota.json`, `quota.read_at`, `quota.log`,
`deferred_stalled.json`,
`budget.json`, `ci.json`, `ci.read_sha`, `ci.log`, `plan.json`, `plan.head`,
`clerk_queue.md`, `clerk_brief.last.md`, `clerk_queue.dispatched`,
`f_numbers.issued` (one `F<n>` per line, kept for good), `mechanize.nudged`,
and an optional config.json (`{"model": ..., "effort": ...}`) for the
orchestrator row.
For hooks, a malformed input or an unreadable state file prints one line to
stderr and exits 0, because a failing hook can wedge the session.

Hook configuration (in `.claude/settings.json`, installed by the
orchestrator):

```json
{"hooks": {
  "PostToolUse": [{"matcher": "Agent", "hooks": [{"type": "command", "command": "python3 -I \"$CLAUDE_PROJECT_DIR\"/tools/agents/dashboard_lanes.py post-agent", "timeout": 10}]},
    {"matcher": "SendMessage", "hooks": [{"type": "command", "command": "python3 -I \"$CLAUDE_PROJECT_DIR\"/tools/agents/dashboard_lanes.py post-message", "timeout": 10}]}],
  "SubagentStop": [{"hooks": [{"type": "command", "command": "python3 -I \"$CLAUDE_PROJECT_DIR\"/tools/agents/dashboard_lanes.py subagent-stop", "timeout": 10}]}],
  "Stop": [{"hooks": [{"type": "command", "command": "python3 -I \"$CLAUDE_PROJECT_DIR\"/tools/agents/dashboard_lanes.py stop", "timeout": 10}]}]
}}
```

It runs directly with `python3 -I`, no Bazel needed; the tests are
`//tools/agents:dashboard_lanes_test`.

## merge_lane

Merges a lane's branch into the main checkout (`docs/plan/process.md`, "Merge",
after the rebase and the tests, which stay in the lane):

```
bazel run //tools/agents:merge_lane -- --lane N --branch BRANCH
python3 -I tools/agents/merge_lane.py --lane N --branch BRANCH   # no Bazel
```

It runs in the main checkout (`DCFS_MAIN_REPO`, default
`~/Sources/dircachefs`) and reads the lane clone at `lanes/lane-N` in it. It
refuses, naming why on stderr and exiting 1, when:

- the main checkout is not on `main`, or has uncommitted changes to tracked
  files;
- the lane does not exist, or `BRANCH` adds nothing to main;
- `BRANCH` is not a fast-forward of main. It never cherry-picks: rebase the
  branch on main in the lane, so that every commit keeps its hash, which the
  `.git-blame-ignore-revs` entries need;
- `.github/ci/commit_subjects.sh` fails over the new commits (checked before
  main moves);
- `python3 -I tools/repo_shape.py --pinned-guides=DIR` fails on the merged
  tree: main is put back where it was with `git reset --keep`, which refuses
  rather than lose a change, and the tree was clean;
- the pinned Google guides are missing: repo_shape's `stub_source_anchor`
  reads them, and the main checkout has no `bazel-*` symlink to find them by
  (a walk of those symlinks hid this, and is gone). `bazel run` gives
  merge_lane the archive's files as data (`--pinned-file`, the runfiles path
  of `cppguide.html`) and merge_lane hands their directory to repo_shape as
  `--pinned-guides=DIR`, the one way repo_shape gets them. land, which runs
  the `python3` form of merge_lane, passes the same runfiles files of a built
  `//tools/agents:merge_lane`. A path that is not given (a direct `python3`
  run has none), or holds no
  `cppguide.html`, `pyguide.md` or `shellguide.md`, is no answer and refuses
  ([fail-no-answer](../../docs/rules/process/fail-no-answer.md)), naming the
  path, before main moves; `--check` reports it as a reason and skips the
  repo_shape run. The data is `//third_party/google_styleguide:guides`,
  which besides the Markdown renderings lists the archive's own three raw
  files.

- a red target on `main` is one the merge can change (the broken-main rule,
  [`docs/rules/process/broken-main-blocks-merges.md`](../../docs/rules/process/broken-main-blocks-merges.md);
  below);
- `merge_lane.py` or `premerge.py`, as the process loaded them (`__file__`, the
  runfiles copy under `bazel run`), has other content than
  `refs/heads/main:tools/agents/` of the main checkout (F218,
  [`docs/rules/process/merge-through-merge-lane.md`](../../docs/rules/process/merge-through-merge-lane.md)):
  the gate that passes a branch is main's, never the branch's own, so a branch
  cannot delete or loosen it (the D1 step's first `--check` ran its own
  `merge_lane.py`, whose bound it had deleted, and did not show the bound).
  `check_gate_source` compares git blobs, not paths, and runs first, for
  `--check` and for a merge; `--mark-red`, `--clear-red` and `--list-red` are
  exempt. A source it cannot compare (no `main` ref, no file at that path in
  `main`, a file it cannot read) is no answer and refuses
  ([fail-no-answer](../../docs/rules/process/fail-no-answer.md)). land runs
  it from the gate checkout `<lane>.gate` at origin/main, as
  `python3 -I <lane>.gate/tools/agents/merge_lane.py` with no Bazel there
  (the inputs are Bazel's, built in the lane: "land", below). Not covered:
  `dashboard_lanes.py` (the lock, the lane state and the paths, no verdict),
  the files the gates run (`commit_subjects.sh` runs from `main`'s tree,
  `repo_shape.py` from the branch's tree in a check and after the
  fast-forward in a merge), and a caller that imports `merge_lane()` or
  `check_lane()` as a library instead of `main()`.

On success it prints the old and new tip and the commit count, and clears the
lane's state in the dashboard (`lane-state lane-N clear`, under the dashboard
lock). It never pushes and never squashes (process 4a lands each slice's
commits as reviewed), and never runs `test_first_tool`, which stays with the
orchestrator, in the lane. The tests are
`//tools/agents:merge_lane_test`, over fake repositories
(`testonly/lane_fixture.py`) with stand-ins for the two checks.

### Asking before merging: `--check`

```
bazel run //tools/agents:merge_lane -- --check --lane N --branch BRANCH
python3 -I tools/agents/merge_lane.py --check --lane N --branch BRANCH   # no Bazel
```

The `python3` form has no test graph (only `bazel run` supplies it), so while
`main` has a red target it reports every branch as refused for that ("no test
graph"); it is only for a `main` with nothing red. It has no pinned guides
either, so it refuses for that too unless `--pinned-file=PATH` names the
`cppguide.html` of the archive.

Prints `ok: ...` and exits 0 when a merge would land, or `refused: ...` with
**every** reason, one per `- ` item, and exits 1. It is the gates of a real
merge in the same functions (`gates()`, which a merge stops at the first
refusal of and a check collects from), not a copy: the main checkout on `main`
and clean, the lane and the branch, a fast-forward, the broken-main rule (the
red-target closure and the global build inputs, above), the commit subject
gate and `tools/repo_shape.py`. There is no other gated-file check in
`merge_lane`. The closure and subject gates, which read `main..BRANCH`, do not
run when the branch is not a fast-forward, since the range then says nothing;
`repo_shape` reads the branch's tree and runs whenever the branch resolves.
The branch is `refs/heads/BRANCH` in the lane for a check and for a merge (a
tag is refused by both).

It changes nothing: it does not fetch (git in `main` reads the lane clone's
objects as alternates, so no `FETCH_HEAD` and no objects land in `main`), does
not merge, clear the lane's state or write a trace, and runs `repo_shape.py`
over the branch in a shared clone of the lane in a temporary directory that it
removes, after copying `main`'s untracked files (ignored ones too, symlinks
kept as symlinks) and empty directories into it where the branch has no
file, except `lanes/` (gitignored, tens of GB, never read by `repo_shape`):
that is the tree a real merge leaves in `main` and runs it over, so an
untracked file that trips a `repo_shape` check refuses both. It also refuses,
naming each path, when `main` has an untracked file where the branch adds a
file, below one or above one (`git merge --ff-only` will not overwrite it;
ignored files it does overwrite, so they are no reason). The copy is the
only part that could not be exact: a file it cannot copy is a refusal reason
("cannot tell"), never `ok`, so the check errs towards refusing. A lane
directory that is no git repository is a reason, not a stderr line. It reads
the red record and the test graph like a merge (`bazel run` gives it the graph).

### The record of red targets

`merge_lane` keeps the targets known to be red on `main` in `red_main.json`
in the dashboard directory (`DCFS_DASHBOARD_DIR`, default
`~/.cache/dcfs-dashboard`), beside `lane_states.json`: a map from the Bazel
label to its `owner` and the `step` that fixes it. An entry without both is
refused when it is written and when the file is read. The orchestrator, or a
CI job that sees `main` go red, edits it with the same program, under the
dashboard lock:

```
bazel run //tools/agents:merge_lane -- --mark-red //pkg:the_test --owner russ --step F9
bazel run //tools/agents:merge_lane -- --clear-red //pkg:the_test
bazel run //tools/agents:merge_lane -- --list-red
```

Mark a target when `main` is found red; clear it when `main` is green on it
again (the fix landed, or `main` was repaired another way). Nothing clears an
entry by itself: a landed fix does not, because CI, not the tool, says whether
the fix worked.

### What a red target blocks

A merge is refused when, among the files it changes (`git diff` of `main` to
the branch, a removed file as `main` has it):

- a target of the record is among the merge's **affected tests**: the tests
  that read a changed file, directly or through other rules (`tests ^ rdeps`),
  or, for a changed `BUILD.bazel`, a rule of its package. The message names the
  target, its owner and step, the changed files it reads and the commands that
  clear it. Or
- the merge changes a **global build input** that Bazel's graph does not show,
  while any target is red: `.bazelrc`, `.bazelversion`, `.bazelignore`,
  `MODULE.bazel`, `MODULE.bazel.lock`, anything under `.github/`,
  `third_party/llvm/` (the toolchain) or `toolchains/`, and any `.bzl` file
  (the `BUILD` files that load it are not in the graph either).

The step that is the target's fix is exempt from that target (the branch
`step-F9` is step `F9`), and from that target only. A red main blocks a docs
merge only when the change reaches the red target through the test graph (russ,
2026-11-01: "docs are code"). Any other merge proceeds, provided the target has
an owner and a step, which the record requires. That the merge's tests pass is
the pre-merge record's (next section); `merge_lane` never runs tests.

With a target red and no test graph (the tool was not started by `bazel run`),
the merge is refused, never guessed; with nothing red the graph is not read
(unless `DCFS_MERGE_TRACE` is set, which records each merge's affected set).
`bazel run` gives the two paths as runfiles paths (`$(rlocationpath ...)`),
which the tool looks up in the runfiles tree.

The affected set is **data, not a query** (F200). `bazel run` holds no
output-base lock once the build ends (Bazel 9.2.0: a nested
`bazel --noblock_for_lock info` on the same output base ran while a
`bazel run` program ran, tried on 2026-10-27); the data is a cached,
declared input, not a lock workaround. `merge_lane` is a
`py_binary` with `//tools:test_graph` and `//tools:test_list` (the genquery
outputs `test_first_tool` reads, `tools/test_graph.h`) as `data`, and its
`TestGraph` reads the same XML. The graph is Bazel's, built from the checkout
that ran `bazel run`: run it from the main checkout the merge is for. A new
file is in no rule yet, so a new rule's own `BUILD.bazel` change is what
reaches its tests.

The rule is modelled in `formal/mergegate.tla` and the tool's runs are
validated against it (`formal/README.md`, "The merge gate model"); with
`DCFS_MERGE_TRACE` set to a file the tool appends one JSON line per `mark`,
`clear`, `land` and `refuse`. The tests of the record, the graph, the exemptions
and the trace lines are in `merge_lane_test.py`.

### The pre-merge record

The lane's pre-merge tier is one command, with no hand-picked targets
(`docs/plan/notes/test-regime-2026-10-29.md`, "The production path", step 1):

```
cd ~/Sources/dircachefs/lanes/lane-N
python3 -I tools/agents/bazel_gate.py bazel test --config=presubmit //... \
    > .review/presubmit.log 2>&1
```

It runs every small and medium test (`test:presubmit` in `.bazelrc`) that a
wildcard pattern selects, cached. main then fast-forwards to the exact tree
that was tested, so nothing runs again after the merge. A hand-picked set
(`//tools/...`, `//third_party/debian/...`) once missed
`//test/qemu:cov_objects_test`, which reads `//tools/agents:BUILD.bazel`
(found at F207-w2); `premerge_set_test` keeps that case, over the real test
graph.

**What writes the record.** `bazel_gate.py` recognises exactly that command
(`premerge.is_premerge_command`). It then supervises Bazel instead of
`exec`ing it, and adds `--build_event_json_file`
(a temporary file outside the checkout). When Bazel exits 0, the lane's git
tree is clean at the start and at the end (`git status --porcelain` empty,
untracked files included, ignored ones not; a git failure is a failure) and
HEAD has not moved, it writes `premerge/<tree>.json` in the dashboard
directory (`DCFS_DASHBOARD_DIR`, default `~/.cache/dcfs-dashboard`, where
`merge_lane` keeps its records), keyed by `git rev-parse HEAD^{tree}`:

```
{"tree": "...", "commit": "...", "result": "pass",
 "date": "2026-10-30T12:00:00Z", "command": "python3 -I tools/agents/...",
 "listed": 353, "executed": 353, "skipped": 3, "marker": true,
 "tests": {"small": {"executed": 12, "cached": 301},
           "medium": {"executed": 0, "cached": 40}}}
```

`listed` is the tests of the tier that Bazel configured and did not skip,
`executed` the tests with a result, **a cached result counted as one**, and
`marker` is the completion marker. `tests` is the same results by size, with
the ones that ran apart from the cached ones. See "The record is evidence"
below for what the three mean to `merge_lane`. A run that changes C++ also
carries a `coverage` part, written after these two writes (see "The
diff-coverage part").

Each write is atomic (a temporary file in the same directory, `fsync`,
`rename`) and nothing is timed. There are two writes: the record with
`"marker": false`, and then, after Bazel's exit and the parse of its summary,
the same record with `"marker": true`. A dirty tree, a moved HEAD or a
failing Bazel writes nothing and the gate says why on stderr
(`no premerge record: ...`). A run on a dirty tree still runs the tests, for
development; only its record is withheld. Any git work tree with a
`MODULE.bazel` at its root counts, the main checkout too: the record is for a
tree, not for a lane.
A record is never written for a failure, so an older pass of the same tree
stands.

**Why the build event file.** Bazel's own summary line ("Executed 3 out of 340
tests: 340 tests pass.") has no sizes, and it is an INFO line that
`--ui_event_filters=-info` (the `agent` config) drops. It is also the line that
reads as zero for a run taken whole from the cache ("Executed 0 out of 19
tests: 19 tests pass."). The build event protocol has each test's size
(`TargetConfigured.test_size`), its runs and cache hits
(`TestSummary.total_run_count`, `total_num_cached`;
`build_event_stream.proto`, https://bazel.build/remote/bep) and the targets
Bazel skipped (`TargetComplete` aborted with reason `SKIPPED`: an incompatible
target, which gets no result). A test whose runs were all cached counts as
cached, and a cached test is a result. The listing is the configured tests of
the tier's sizes (`PRESUBMIT_SIZES`, `.bazelrc` `test:presubmit`) less the
skipped ones: a test of another size is configured too and not run. If the
file cannot be read or has no event, the record says `"tests": "unknown"` and
`merge_lane` refuses it as `unparseable`.

**The record is evidence** (`docs/rules/process/fail-no-answer.md`). A check
that ran on nothing, or did not finish, is no answer, not a pass. The record
is the lane's evidence and `premerge.problem` is the check; it reads the
parts of the combined merge-gate model's `Check` (`list`, `exec`, `marker`,
`fp`; `EvValid` in the model of commit `3308282b`, which the current
`formal/mergegate_combined.tla` no longer names: the trace spec of the next
model slice re-adds it).

**Trust.** The record is self-attestation, not proof. It is a file in the
dashboard directory that the lane writes under its own user, and `merge_lane`
checks its shape, not who wrote it. Deliberate forgery (a hand-written record,
a fake `bazel` on `PATH`, a narrowing flag in `user.bazelrc`) is out of scope
here; the deciding review, the orchestrator and CI are the net behind it. The
check is made to catch honest mistakes: a hand-picked set, a run that tested
nothing, a run that did not finish, a record of another tree.

| Shape (`reason`) | Part | The record | Why it is no answer |
|---|---|---|---|
| `empty` | `list` | `listed` is 0 | nothing was listed, so nothing failed |
| `count_mismatch` | `exec` | `executed` is not `listed` (fewer or more) | a test with no result, or a result with no test |
| `no_marker` | `marker` | `marker` is not `true` | the run was killed after the first write, or an old format |
| `stale_tree` | `fp` | `tree` is not the tree of the tip, or there is no record for the tip's tree | main moved since the run |
| `unparseable` | | not JSON, not an object, a count that is no count, a result that is not `pass`, a file that cannot be read, sizes that do not add up to `executed` | a record that cannot be read is not read as a pass |
| `coverage_missing` | `coverage` | a merge that changes C++ and a record with no `coverage` part, one with no marker, of another version or unreadable | the run ended before the part, or an older gate wrote the record |
| `coverage_stale` | `coverage` | the part is of another tree, or never saw a C++ file the merge changes | the part measured another change |
| `coverage_stale_base` | `coverage` | the part's `base` is not the merge base of main's tip and the tip being merged (a stale `origin/main` gives an older one) | the part measured another range than the one that lands: the message names the base it has and the base it should have |
| `no_lcov_record` | `coverage` | `no_record` is not empty: a changed non-test `.cc` has no record in the report | no test that ran links it, so none of its lines ran |
| `uncovered` | `coverage` | the tool exited 1 | changed lines or branches have no hit |
| `coverage_error` | `coverage` | the tool exited 2, or `bazel coverage`, the test graph or the tree failed | no verdict |
| `coverage_deferred` | `coverage` | the policy switch was `defer` for core code | "deferred coverage is not available yet" |

The tests of the sizes must add up to `executed` too (else `unparseable`). A
fully cached run with 19 listed and 19 cached results is an answer; a
parser that took "Executed 0" for the count of results would see 0 of 19, and
`premerge_test` has the case.

**What `merge_lane` does.** A merge is refused unless
`premerge/<tree>.json` exists for the tree of the branch tip and
`premerge.problem` has nothing against it (the table above). The tree of the
tip is the tree main fast-forwards to, so a record of an earlier tree is
refused as `stale_tree`. The message names
`docs/rules/process/fail-no-answer.md`, the shape in backticks, the command
above and the lane's directory. A merge that changes C++ (`premerge.is_code`
over its own changed files) is also judged by `premerge.coverage_problem`, on
the `coverage` part (the shapes below the first five). The record belongs to
the tree: a reworded or rebased commit with the same tree needs no new run.
Every merge needs a passing pre-merge record for its exact tree (every merge,
docs included: russ, 2026-11-01: "docs are code"). `--check` reports a missing
record as a reason and changes nothing.

**The trace of the evidence.** With `DCFS_EVIDENCE_TRACE` set to a file, both
tools append one JSON line per event (one `O_APPEND` write each; `s` is the
step, the branch less `step-`). It is a file of its own, not
`DCFS_MERGE_TRACE`, because `formal/MergeTrace.tla` rejects an event it does
not know. The events stand for the actions of
the evidence actions of the combined merge-gate model (of commit `3308282b`;
the current `formal/mergegate_combined.tla` does not name them yet, the trace
spec of the next model slice does):

| Event | Written by | Fields | Model action |
|---|---|---|---|
| `record` | `bazel_gate.py`, once per write of the record | `tree`, `listed`, `executed` (null when the summary was unreadable), `marker`, `coverage` (the verdict of the part that write carried, else null) and `coverage_marker` | the lane's run: `Fresh`, or `RunBad(m, "empty")` and `RunBad(m, "nomarker")`; the model has no coverage part, so these two fields are outside it |
| `check_accept` | `merge_lane` (a merge, not `--check`) | `tree` | `EvValid(m)` where `Land(m)` follows |
| `check_refuse` | `merge_lane` (a merge) | `tree`, `reason`: `empty`, `count_mismatch`, `no_marker`, `stale_tree`, `unparseable`, `coverage_missing`, `coverage_stale`, `coverage_stale_base`, `no_lcov_record`, `uncovered`, `coverage_error` or `coverage_deferred` | `~EvValid(m)`, then the lane's `Redo(m)` |

### The diff-coverage part

CI checks that every line and branch a push adds or touches has a hit
(`diff_coverage_check`, below). The pre-merge record holds the same answer for
the lane's change, so that a merge does not wait for CI to say it. The form
and its cost are measured in
`docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md`: the full CI run took
40:50 here (the "37 minutes" that this document used to say), the affected
tests of a small C++ change 13 to 42 s, a change with no C++ nothing, and a
core `dcfs/` change about 34 minutes whatever the form.

**What runs**, in `bazel_gate.py`, right after the presubmit command exits 0
on a clean tree and its record is written (`premerge.Run.cover`), inside the
same Bazel claim, with the same startup options and caps, and with signals
reaching what it starts. The tree must be clean again at the end.

1. **No changed C++** (no `.cc` or `.h` under `dcfs/`, `bench/` or `tools/`
   that `git diff` of the merge base and HEAD adds or changes: the files the
   check reads, `premerge.is_code`): verdict `none`, "0 changed lines",
   nothing is run, cost 0. That is a step of Python, shell, docs or formal.
2. **Changed C++:** the affected tests are `TestGraph.tests_reading` of
   `merge_lane.py` over `//tools:test_graph` and `//tools:test_list`, in the
   presubmit tier (`bazel_gate.affected_tests`): the same function and data
   as the broken-main rule's, not a second `rdeps` query, so that the gate and
   the merge cannot disagree. Bazel builds the two outputs
   (`bazel build`) and `bazel info bazel-bin` says where they are; the tool
   cannot query from inside `bazel run`, which is why `merge_lane` itself
   never runs tests and the step runs here instead. Then `bazel coverage` runs
   the tests (`premerge.COVERAGE_ARGS`: `--config=presubmit`, `--keep_going`,
   `--skip_incompatible_explicit_targets`, `--test_output=errors`), with the
   repo's own instrumentation filter (`.bazelrc`, `coverage`) and the test
   cache on; the report of any earlier run is removed first (a run that finds no
   test leaves the old one); `.github/ci/filter_lcov.sh` cuts the report as
   `coverage.sh` does (one script, both call it); and
   `bazel run //tools/diff_coverage:check -- --base=MERGE_BASE --lcov=REPORT`
   runs the check as CI does (`premerge_test` compares the call with
   `ci.yml`). It reads the combined report where `bazel coverage` wrote it
   and makes the `git diff --diff-algorithm=myers -U0` of merge base and HEAD
   itself, in memory: the step writes no file, so the tree is byte-identical
   before and after it, ignored files included (`premerge_test` snapshots it).
   Its exit status is the verdict: 0 ok, 1 uncovered, 2 no verdict.
3. **The base** is `git merge-base HEAD origin/main`, taken after a fetch of
   main into that ref (`premerge.fetch_main`, refspec `BASE_REFSPEC`, forced):
   main's tip as `origin` (the main checkout) has it now, not the ref as the
   lane's last fetch left it. A fetch that fails is a part with verdict `error`
   and no `base` (`coverage_error`), never a fall back to the stale ref. The
   ref in `DCFS_PREMERGE_BASE` is a test's override: it is read as it is, no
   fetch is made, and `merge_lane` refuses its base unless it is the merge base
   of main and the tip. A lane whose `origin/main` was behind main used to
   measure a larger range than the change that lands (main's commits since
   counted as the lane's).

**The part**, in the record (`coverage`):

```
{"version": 1, "marker": true, "tree": "...", "tip": "...", "base": "...",
 "changed_cc": ["tools/agents/a.cc"], "changed_lines": 30,
 "verdict": "ok", "tool_exit": 0,
 "tool_last_line": "diff_coverage: ok: 30 changed lines checked, none ...",
 "no_record": [], "tests": ["//tools/agents:a_test"],
 "lcov": {"tools/agents/a.cc": {"LF": 20, "LH": 20, "BRF": 6, "BRH": 6}},
 "policy": "run", "reason": null}
```

`verdict` is `none`, `ok`, `uncovered` (the tool exited 1), `error` (the tool
exited 2, or `bazel coverage`, the test graph, git or the tree failed: `reason`
says which) or `deferred`. `no_record` lists the changed non-test `.cc` files
that the tool names as having no record in the report. The part has its own
completion marker: it is written once when nothing ran (`none`, `deferred`,
an error before the run) and in two writes otherwise, the first with
`"marker": false` before anything runs, so a run killed in between leaves a
part that `coverage_problem` refuses as `coverage_missing`. The command exits 1
when the verdict is not `none` or `ok`, and prints the tool's findings.

**What `merge_lane` asks** (`premerge.coverage_problem`), for a merge whose own
changed files (`old..tip`) include C++: the part is there, finished and of this
`version`; its `tree` is the tip's tree; its `base` is the merge base of main's
tip and the tip (`git merge-base`; for a fast-forward, main's tip), so the
range is exactly the change that lands (`coverage_stale_base` otherwise; the
tree key cannot tell it: main can take a commit that changes no file, and the
lane's rebase on it keeps the tree the part is of); every changed C++ file
of the merge is in `changed_cc`; `no_record` is empty; and the verdict is `ok`.
The shapes are in the table above.
**A record of the F277/F277b code has no part**, so it lands a merge with no
changed C++ and only that: for one that changes C++ it is `coverage_missing`,
and running the pre-merge command again on the same tree writes the whole
record anew, part included. A change of the part's format is a new `version`,
and the older records are read the same way (missing).

**The fail-open case (closed in CI too).** `diff_coverage_check` demanded a
record only for a non-test `dcfs/*.cc`; a changed `tools/` or `bench/` `.cc`
that the report had no record of was skipped without a word, and a per-merge
run on too few tests could pass it. The tool now names it under every prefix
(`no coverage record`, listable in `docs/coverage.md` by the text
`(no coverage record)`), so CI refuses it too. That tightens CI: a change to
a `main` that no instrumented test links now needs its row. The gate records
the same files in `no_record`, and `merge_lane` refuses them as
`no_lcov_record`.

**The policy switch** (russ decides the policy). `DCFS_COVERAGE_POLICY` is
`run` (the default: the step runs, however long) or `defer`. For a change that
includes core code (a non-test `.cc` or `.h` under `dcfs/`, whose tests make
the step take about 34 minutes), `defer` records verdict `deferred` with the
reason and runs nothing, and `merge_lane` refuses it as `coverage_deferred`:
"deferred coverage is not available yet", because the verifier that would
own it does not exist. The switch is there so that the choice is one value
and nothing drops coverage silently. Any other value is an error. A change
without core code is unaffected by `defer`.

**Limits.** Outside the diff-coverage part, and covered only by the presubmit
test run and by CI's full coverage: C++ under `third_party/` (for example
`third_party/debian`'s `sha256`, which the
`.bazelrc:143` filter does not instrument, F276), and changes to `.bzl`,
`BUILD`, `BUILD.bazel` and `MODULE.bazel` files (not C++, though they can change
what is instrumented or which tests run). A step that changes only these
records "0 changed lines". CI has the same blind spot.

The affected set can be wrong about a test that runs a binary the
graph does not declare; for `dcfs/` it cannot turn a CI failure into a pass,
because a file with no record is named. The coverage gate (the total against
the baseline) stays in CI, and so does the full `coverage.sh`, as the
backstop. `docs/coverage.md` exemptions apply as in CI.

**What it does not change.** The large and enormous tiers are not in this
tier; when they run, and that the merge gate needs no result from them, is in
`docs/rules/process/broken-main-blocks-merges.md`.

**Which command lines are the pre-merge run.** Flags are read in their
`--name=value` spelling only (a value in a separate word is not guessed), and
each flag has one spelling: a bare flag takes no `=value` (`--keep_going=yes`
is refused) and a valued one needs it (a bare `--cache_test_results` is
refused). Anything not in the table makes the run NOT a pre-merge run: it runs
as it was asked and writes no record. `premerge_test` checks that the table
names every allowed flag as `premerge.py` spells it.

| Flag | Decision | Why |
|---|---|---|
| `test`, `--config=presubmit`, the pattern `//...` | required, once each | the tier and the whole set |
| `--config=agent` | allowed | only quiets the output |
| `--output_base=`, `--output_user_root=`, `--batch`, `--nobatch` (startup) | allowed | where Bazel's state is |
| `--test_output=`, `--ui_event_filters=`, `--test_summary=`, `--curses=`, `--color=`, `--show_result=`, `--progress_report_interval=`, `--noshow_progress`, `--show_progress`, `--verbose_failures`, `--noverbose_failures` | allowed | what is printed |
| `--local_test_jobs=`, `--jobs=`, `--local_resources=` | allowed | how many run at once |
| `--keep_going`, `-k`, `--nokeep_going` | allowed | all tests still run; exit 0 still means all passed |
| `--nocache_test_results`, `--cache_test_results=` | allowed | an uncached run runs more, never fewer |
| `--test_tag_filters=`, `--test_size_filters=`, `--test_lang_filters=`, `--test_timeout_filters=`, `--test_filter=` | refused | narrow the set |
| `--build_tests_only` | refused | the build no longer covers non-test targets |
| a second pattern, a `-//pkg/...` pattern, `--`, `--target_pattern_file=`, no pattern | refused | not `//...` |
| `--config=fast`, `--config=asan`, any other config | refused | another tier or another build |
| `--test_arg=`, `--test_env=`, `--test_timeout=`, `--define=`, `--copt=`, `--platforms=`, `-c`, `--compilation_mode=`, `--action_env=` | refused | change the tests, the build or the verdict |
| `--runs_per_test=`, `--flaky_test_attempts=` | refused | change what a pass means |
| `--build_event_json_file=` | refused | the gate adds its own |
| `--bazelrc=` and every other startup option | refused | can add any flag |
| any flag not named here | refused | an unlisted flag may narrow the set |

The command line is what is checked; a flag in an rc file (`user.bazelrc`) is
not seen, but the counts in the record are: a record whose counts are far below
`//tools:test_list`'s presubmit tests shows it.

Tests: `premerge_test.py` (the classifier table, the build event counts, the
record against real git repositories, `problem` and `coverage_problem` shape by
shape, the coverage step against a fake Bazel with the real check and filter,
`bazel_gate.py` as a process with a fake `bazel` and a lock directory of the
test's own, and its trace), `merge_lane_test.py` (`PremergeTest`: one refusal
per shape, with its message and its trace event) and `premerge_set_test.py`
(the set, and the affected tests over the real graph).

## sweeps

Scheduled cleanup sweeps (step 25.69), run from cron after a quota reset:

```
python3 -I tools/agents/sweeps.py weekly [--dry-run]   # all four sweeps
python3 -I tools/agents/sweeps.py daily [--dry-run]    # stale-state only
```

Each sweep is a `foreman --single --read-only` job (see "foreman") whose
report lines start with `FINDING:`: `doc-drift` (design.md, testing.md and
the READMEs against the code), `unenforced-rules` (rules with no check, each
with a proposed one), `plan-hygiene` (done steps not on main, follow-ups
whose trigger fired, review-findings rows open after their step merged) and
`stale-state`. Each job passes `--role survey` to foreman, which resolves
the chain's pick and runs its backend, model and effort. The summary's
`Routed:` line records foreman's route, not a separate pick by sweeps.py.
A refusal (including an exhausted chain) counts as a failed job and says
why. Foreman's `--min-weekly-pct 5` gates the Claude week, the agy pools
its sessions use, and the Go and ChatGPT Plus windows.
The `stale-state` job reads its facts from its prompt (its sandbox binds only
its out dir) and proves it: the prompt carries a `Facts id`, and a `report.md`
without a `FACTS-READ: ID` line (the worker puts it in its final message,
which foreman saves as `report.md`), or without a report, is a failed job,
loud in `summary.md` and in the line to Lamport's inbox (F866), and its
findings are not taken. The worker judges from the facts alone (the run
directories are outside its sandbox). The line's `failed jobs: N` counts
every job that did not run to a report, skipped ones (no lane, no route)
included. Every job passes `--wake-cmd` for Lamport's inbox, so foreman's
end notice of a job, success or failure, reaches the run's owner and no longer
Main (a cron launch sets no `DCFS_DISPATCHER`, and the notice went to Main).
F866 asks that completions go to the dashboard or nowhere: they still go to
Lamport's inbox, which is not Main but is not nowhere either, and foreman says
"done" for a job whose proof is missing before the sweep marks it failed, so
the sweep's own summary line is the verdict.

The script itself acts in `stale-state`, and only on what it proves
finished; everything else is reported. Every action checks its conditions
again just before it runs, since an agent can start in between:

- a `step-*` branch in the main checkout or a lane whose tip is an ancestor of
  main is deleted with `git update-ref -d REF SHA` (the sha seen at plan
  time, so a branch that moved stays), unless it is checked out, the lane is
  in use (an agent in `running.json` through `setup_lane.recorded_agents`, or
  a process with its cwd in the lane or its argv naming it), or a rebase,
  merge or cherry-pick is in progress. The main checkout is judged against
  its own `refs/heads/main` and is never fetched into; lanes are fetched with
  `--no-write-fetch-head`, so no `FETCH_HEAD` changes. A squash-merged branch
  is only reported;
- a clone directly under `/tmp/opencode` is removed when no process has its
  working directory in it or names it, no rebase, merge or cherry-pick is
  in progress, its `.git` is a directory with no linked worktrees,
  `git status --porcelain --ignored` is clean (ignored `bazel-*` symlinks,
  `__pycache__` and `user.bazelrc` excepted), `git stash list` succeeded and
  is empty, nothing in it was modified in the last 24 hours, and every ref but
  `refs/remotes/*`, and HEAD, is contained in main; a symlink is never
  followed. An idle Bazel server with the clone as its workspace is shut down
  first, and its output base, which stays in `~/.cache/bazel`, is reported to
  delete by hand;
- a Bazel server (a `java` process named `bazel(...)`) whose working
  directory is in the main checkout or a lane gets `bazel shutdown` there,
  when no Bazel client, no other process with its cwd in or its argv naming
  that workspace, and no `running.json` entry for it uses it (a process in a
  lane belongs to the lane, not to the main checkout); the sweep itself and its
  ancestors do not count;
- foreman runs older than 14 days and the dead session scratchpad are listed,
  never deleted.

Nothing outside `~/Sources/dircachefs` and `/tmp/opencode` is touched, and
Docker never. The run writes `~/.cache/dcfs/sweeps/DATE-SET/summary.md`,
adds one clerk-queue item per sweep with findings
(`dashboard_lanes.py clerk-queue add`), and ends with one line to
Lamport's (foreman-11's) inbox: `foreman_session.py` on
`~/.cache/dcfs/foreman-11.session.json`, "SET: N findings, summary SUMMARY".
Main hears only exceptions.
What is left only because something is busy is listed under "Left because
busy" and is neither a `FINDING:` line nor queued; what the script is unsure of
or failed to do is a `FINDING:` line and is queued whether or not the foreman
job ran. `--dry-run` lists the jobs and actions, and takes none (it fetches
main's objects into a lane or clone to prove it merged; no ref moves, and the
main checkout is not touched). The
crontab lines are the orchestrator's (follow-up F59). The tests are
`//tools/agents:sweeps_test`, with fake foreman, process table and
foreman session over real git repositories and directories.

## setup_lane

Sets a lane up for an agent:

```
bazel run //tools/agents:setup_lane -- --lane N --branch BRANCH
python3 -I tools/agents/setup_lane.py --lane N --branch BRANCH   # no Bazel
```

It fetches `main` from the main checkout (`DCFS_MAIN_REPO`) into
`lanes/lane-N`, runs `git checkout -B BRANCH FETCH_HEAD` and prints the branch
and main's tip. It refuses, changing nothing and exiting 1, when:

- the lane has no `user.bazelrc` (gitignored, so it survives the checkout:
  copy it from the main checkout);
- the lane has uncommitted or untracked files (ignored files do not count);
- something is working in the lane. That is an agent the dashboard recorded on
  it (`running.json`, which `post-agent` and `subagent-stop` keep), or a
  process whose working directory is inside the lane, read from `/proc`. The
  tool's own process and its ancestors (a `bazel run` started from the lane)
  and the lane's Bazel server, a process titled `bazel(...)` that AGENTS.md
  says stays running, do not count. Two dispatchers used one lane on
  2026-10-23; each would now have been refused by the other's agent or shell.

A process that is working in the lane but has another working directory, or an
agent launched without a hook, is not seen. The scan skips an entry the kernel
refuses to this user (`PermissionError` reading `/proc/PID/cwd`, which is every
process of another user, root's included) and a process that exits while it
runs (`FileNotFoundError`, `ProcessLookupError`): neither is one of ours. Any
other error is not skipped and fails the tool. The tests are
`//tools/agents:setup_lane_test`.

## land

Admits a lane's reviewed step branch to the FIFO merge queue. One runner tests
the head batch as one tree in the reserved trusted lane
`lanes/lane-200` (`land.QUEUE_TREE`), then fast-forwards main to that
exact tested tip.
Failing batches are bisected; only a failing singleton returns to its author
with the failing target named (F1080):

```
python3 -I lanes/lane-N.gate/tools/agents/land.py --lane N --branch BRANCH
```

Main's copy, from the gate checkout beside the lane (a worktree at
origin/main that the foreman makes), with the branch checked out in the
lane: never the branch's own `tools/agents/land.py` (F474). Admission runs in
`lanes/lane-N`; integrated batches run in the reserved `lanes/lane-200`.
A singleton already on the exact base retains its warm author checkout.
Its presubmit writes `.review/premerge_failure.json` there on failure and
refreshes its adjacent `.gate`; the source branch itself is not rewritten.
Each step's commands write both streams to
`.review/land-NAME.log` in the lane, truncated at the step's first
command, as `> .review/land-NAME.log 2>&1` writes; that is the evidence
a failure quotes. There are no model calls, timers, polling or infrastructure
retry loops. Queue iterations are the actions of `formal/merge_queue.tla`.
A land whose commit another land's batch holds waits for that runner's lock
(`merge_queue.runner.lock`), for as long as the batch's presubmit takes, which
is hours for a full tree. Before it waits it prints a line that starts
`land: waiting for the queue's runner` and names the members and the base of the
batch under test, or says that it tests no batch now (F1384). A land that ends
while it waits (a caller's limit, a closed session) loses nothing: its commit
stays queued and is tested with its batch while a land runs the queue, as long
as its lane stays clean, on that branch and at that tip; otherwise the runner
drops it. When no land runs the queue, run land again with the same tip. A
receipt says how a commit's batch ended, and old receipts are pruned. To
retry, run land with the tip unchanged, which joins the wait again; a new tip
replaces the queued one, and when the replaced commit is in the batch under
test, that batch is tested again from the start ([land runs
detached](../../docs/rules/process/land-runs-detached.md)).
The runner never pushes. Only pre-admission staleness rebases the author;
after admission, integration never rewrites that frozen reviewed source.

`--dry-run` runs step 1 and stops (F867): the fetch, the clean tree, the
ancestor check and the follow-ups rows, which need no review. It changes
nothing: no regate (a main that moved is a refusal that says so), no tip
rewrite, no presubmit, no lock, no merge. It also does not hand over to the
gate checkout's land.py or refresh that checkout, so it judges with the
copy that started it: run it from the gate checkout, refreshed to origin/main
as a land refreshes it (`lanes/lane-N.gate`), and a refusal it gives is
main's; started from the lane it is the branch's own copy, which F474 forbids
for judging. A foreman runs it that way before a review is asked for, to find
a refusal main's land would give first.

1. **ancestor**: `git fetch -q origin`, then the tree must be clean
   (`git status --porcelain` empty; else step 1 fails naming "rebase onto
   origin/main in the lane and run land again") and origin/main an ancestor
   of HEAD (`git merge-base --is-ancestor`, exit status 1 means no). A main
   that moved, as it has when another land merged, is the regate at once (the
   hand-over below first, as the fetch is done): land rebases the branch,
   carries the verdicts of the old tip (patch-id; F645 is the limit) and
   runs step 1 again. A conflict or a record that cannot be carried is the
   refusal, with the branch put back where it was.
2. **review**: the branch adds a commit to origin/main, and the review
   verdicts recorded for the tree of HEAD pass against origin/main
   (`review_verdict`, below: no record, no `dcfs-style-reviewer` verdict, or
   a role whose deciding round is `FIX` or `BLOCK`, refuses, and a record
   that cannot be read is no answer; merge_lane judges the same again in
   steps 4 and 5, so a direct merge_lane run cannot skip the review). A
   `Reviewed-By` trailer on an
   earlier commit of the branch must be one that a record of that commit's
   tree gives, else the step names the commit. Then land writes the tip's
   `Reviewed-By` trailers from the records and from nothing else, replacing
   any the tip had, and prints them (`land: review: ...`). See "The
   trailers" under `review_verdict` for how.
3. **presubmit**: after `Enqueue`, the runner integrates the captured FIFO
   prefix onto origin/main with patch-id verdict carry, then runs one
   `bazel test --config=presubmit //...` through main's gate. Its evidence
   belongs to the combined tree, not to the intermediate member trees.
   The presubmit always runs outside the land lock. A runner flock prevents
   concurrent runners, while the short dashboard lock permits new admissions.
   Before touching the queue file, and after each fetch of main, land checks
   that main's `land.py` and the modules it loads are the bytes this process
   started on, and hands over to main's copy otherwise.
4. **check**: take `lanes/.land.lock`, fetch main and recheck source tips. A
   changed base or member invalidates this result; release the land lock and
   integrate/test the new snapshot; there is no under-lock rebase. Build
   merge_lane's runfiles inputs in the tested checkout, then invoke main's
   `merge_lane.py --check` with `--batch-record` and `--batch-repo`. Its member
   chain gate checks each source and integrated review, patch identity and
   red-main effects, then the common premerge, commit-subject and repo-shape
   gates check the combined tree. A refusal here answers by status: 1 is a
   defect of the tree, and land applies
   `Reject` (split, or eject the singleton naming
   `//tools/agents:merge_lane`); 3 is no answer, and land fails the step and
   ejects nobody; 4 is a drifted member, and land applies `Invalidate`.
   Main moving also applies `Invalidate`.
5. **merge**: under the same land lock, main's merge_lane runs those gates
   again and uses `git merge --ff-only` to land exactly the tested tip. A
   pending-land journal precedes ff, so restart can acknowledge an already
   landed prefix without retesting or removing later admissions. Commit-keyed
   receipts let waiting invocations observe another runner's result.

A failed presubmit with authoritative BEP failing-target evidence applies
`Reject` (the evidence is `.review/premerge_failure.json`: Bazel statuses 1
and 3 name the failed `TargetComplete`/`TestSummary` targets, any other
status, such as 8 or 128+signal, names none; an uncovered diff names
`//tools/diff_coverage:check`): halve the batch, test its head half, or
return the failing singleton with its target and
`.review/land-queue-failure.log` at the author lane.
An attributed construction refusal returns only its named member to the
author with a receipt and `needs-fix`; unrelated members continue. A valid
targetless batch diagnostic still permits a split, but cannot blame a
singleton. Missing or invalid diagnostics stop as infrastructure errors.
The state files, recovery protocol, batch-size choice and
remaining trace gap are in
`docs/plan/notes/merge-queue-design-2026-11-21.md`.

A land that fails on a commit that neither landed nor is still queued rewrites
the tip without the `Reviewed-By` trailers its step 2 wrote (F1360,
`unwrite_trailers`), and prints the two ids: left there, they would stand on
an earlier commit once the author commits a fix on top. Under the queue's
lock, the queue's entry of an ejected commit takes the new id
(`QueueState.retip`, which is no action of `formal/merge_queue.tla`) and its
receipt and log move to it, so an unchanged retry is refused as before.
Nothing is stripped from a commit the queue still holds, from one that landed
(by its receipt, or by main's history when the receipt is pruned), from a
branch no longer checked out at the commit, from a commit a land refused
before its step 2 passed (unless that land found the queue holding it, having
ejected it or having landed it), or after a "queue refused" failure. When the
strip ends early, by a failure or an interrupt, before the queue's file holds
the new id, the branch is put back, then the receipt, still under the queue's
lock; after a failure land says that the tip keeps its trailers. An interrupt
gets no such line: when the undo goes through it is raised on out of land.
Once the file holds the new id nothing is put back. When the queue's file
cannot be read, nothing is put back either, and land says that the strip was
not undone and names both ids. When git will not move the branch back (it has
moved on since, its ref cannot be written, or git cannot run), land says
instead that the strip was not undone and which id the commit had before the
strip, whether or not the step's log could be written.

**What is main's and what is the branch's (F417).** `<lane>.gate` is the
persistent detached worktree beside the lane, at origin/main. Main's copies
(from `<lane>.gate`): the harness of steps 3 to 5 (`bazel_gate.py`, and the
`premerge.py` it imports) and `merge_lane.py` with the `review_verdict.py` it
loads, so a branch that edits them is checked by main's copy and merge_lane's
"is not main's" refusal (F218) cannot happen for a branch that is up to date
with main; land prints no way past a gate.

Main's too, by the entry point (F474, Main's ruling): land is started from
`<lane>.gate`'s `tools/agents/land.py`, and right after step 1's fetch it moves
`<lane>.gate` to origin/main and re-executes itself from there once when its
`land.py` is another file or its `land.py`, `review_verdict.py`,
`dashboard_lanes.py` or `premerge.py` are not the bytes the process started on
(the move changed them). A branch's edit of any of them is judged by main's
copy, never run in its own land; a copy started from the lane's own `land.py`
hands over the same way. A gate that cannot be moved, or that has no `land.py`,
fails step 1. The branch's, not main's, are the presubmit's own steps:
`//tools/diff_coverage:check`, `.github/ci/filter_lcov.sh`, the test graph and
the branch's `.bazelrc` `--config=presubmit`, because the presubmit judges the
branch's tree with its own targets. Deciding reviews of these gate tools are
Opus's (guard class). The other hole that stays is F450: the pre-merge
record names no harness, and `bazel_gate.py` and `premerge.py`, the writers of
the record, are not among merge_lane's gate sources, so merge_lane cannot tell
which copy wrote it.

"is not main's" can still print if an outside mover changes a gate source
after land fetched: merge_lane compares its loaded source with the actual
main checkout, not a remembered remote ref. That refusal never lands a stale
tree. A subsequent invocation resumes the admitted commit from queue state.

Before each presubmit, check and merge, land refreshes the tested checkout's
adjacent gate with git only (the reserved `lane-200` is a standalone clone
with its own `lane-200.gate` worktree; a singleton uses its own lane's
gate). A changed base triggers batch integration and presubmit outside the
land lock, not an under-lock regate. The refresh runs
`git checkout -q --force --detach origin/main` in it (`git worktree add`
when it is missing) and never switches the working lane: a `git switch`
there would invalidate its warm Bazel output base. It first checks that
`<lane>.gate` is its own worktree: `git rev-parse --git-common-dir` equals
the lane's and `--show-toplevel` is `<lane>.gate` itself, else the step
fails naming the path (a directory with other content, or the checkout of
another repository, is never overwritten). There are two movers of that
directory, `foreman.py` `prepare_gate_checkout` (the foreman's) and land's
`refresh_gate`; F448 and F108 unify them. Land runs no Bazel in the gate
checkout (the foreman's history check does, for its test-first run): every
Bazel command of land runs in the lane, on its warm output base, and the
only build beside the presubmit is `//tools/agents:merge_lane`, for its
runfiles.

```
python3 -I LANE.gate/tools/agents/merge_lane.py --check --lane N --branch BRANCH --test-graph G --test-list L --pinned-file P --batch-record R --batch-repo W
python3 -I LANE.gate/tools/agents/merge_lane.py --lane N --branch BRANCH --test-graph G --test-list L --pinned-file P --batch-record R --batch-repo W
```

`--batch-record` and `--batch-repo` are given on queued runs only. `--check`
exits 0 when the tree passes, 1 for a deterministic defect of the tree or
range (land applies `Reject`), 3 when it could not answer (a main checkout
that is dirty or off `main`, a gate source that is not main's, unreadable
pinned guides or records, a git error, a red main that the branch can
change, untracked files of the main checkout in the branch's way: land
fails the step and blames nobody), and 4 when a queued member's checkout
moved (land applies `Invalidate`).

Each step prints its name when it starts and its duration when it ends
(`time.monotonic`, for the human; no timeout anywhere). A failure prints

    land: step K (NAME) failed: WHY

on stderr, with the last 20 lines of that step's log under it, and exits 1;
later steps never run. A refusal of the check is repeated as merge_lane
printed it; land adds nothing to it.

Between step 3 and the merge, step 4 under the land lock closes the window
the presubmit opens: it fetches main again, and a main that moved invalidates
the result. A member whose tip is already on main is consumed with an ok
receipt. A resumed land prints the `merged ...` line from the receipt. The
tests are `//tools/agents:land_test`, over
fake repositories (`testonly/lane_fixture.py`, real git) with a fake
`bazel_gate.py` in the gate checkout in place of the gate, as production
invokes all three gated steps through it.

## tell

```
python3 -I tools/agents/tell.py [--deciding] [--outage ROW
    [--outage-scope row|coordinator]] NAME MESSAGE
python3 -I tools/agents/tell.py Main [MESSAGE]
```

Queues MESSAGE in another foreman's inbox by name (F522). NAME is a foreman of
the table in `docs/plan/efforts/README.md` (or its old `foreman-N`); the
message goes through `foreman_session.py` to
`~/.cache/dcfs/foreman-N.session.json`. An unknown name, or a table that
cannot be read, is refused (exit 2) and the valid names are listed.

Every coordinator of the table is reached this way, headless or interactive,
and tell.py chooses the transport, not the sender (Main's instruction in row
F1299, answering russ's question of 2026-12-01, "Shouldn't messaging be using
the inbox anyway?"). A headless coordinator's drainer reads
the message (exit 0). An interactive one (`"mode": "interactive"` in its
STATE, "Foreman sessions" below) is a live Claude Code session; its hooks read
its inbox (`tell.py --hook`, below), and tell says who reads the message:

| tell prints | exit | when |
|---|---|---|
| `queued for X; its live session is woken to read it` | 0 | its watcher hook waits (holds `STATE.watch`) |
| `queued for X; its live session reads it when its current turn ends` | 0 | its watcher woke a CLI that still runs; that turn's Stop hook reads the inbox |
| `queued for X, but no reader of its live session runs ...` (stderr) | 4 | no watcher runs and none woke a CLI that lives: the session is closed, idle past its watcher (14 days), or it has not been restarted since the hooks were added; nothing reads the message until a reader hook runs there, or a drainer once the session is headless again. Until every interactive coordinator session has restarted, the text names the fallback: a message that cannot wait goes by `SendMessage` to the live session ([escalate to Main](/docs/rules/process/escalate-to-main.md)) |
| `tell: no foreman named ...` (stderr) | 2 | a name the table does not list |

tell names a reader only while one is there when it looks: a watcher that
holds its lock, or a CLI that a wake started a turn in and that still runs
(the model's `ReportTrue`). Exit 4 says no reader runs. tell depends on no
hook being installed: without them no watcher ever runs, and every send to an
interactive coordinator exits 4. What tell cannot see is what happens after
it looked: the CLI dies after tell looked, or before its pidfd has ended the
watcher; or `/clear` ends the turn a wake started, so the Stop hook that was
to read runs in a new session. In each the message waits, as for exit 4, for
the next reader hook or a drainer.

`--deciding` marks a land order, a verdict or a gate grant: the receiving
coordinator's turn asks admission as a deciding job, so a burn-rate refusal
cannot defer it and stall a land (F531). A run's end notice is a verdict and
always goes that way (`foreman.py`'s wake command, `wake_orchestrator.py`).
`--outage ROW` puts an outage claim naming the follow-up row ROW on the
message's work (F998): admission exempts it from the quota burn controls while
ROW is open on main's tip and its trigger starts with `OUTAGE`, and the claim
has not expired. The claim reaches only the runs the
turn launches for ROW (F1001, `admission_policy.run_work_claims`, which also
ranks a deferred launch); with `--outage-scope coordinator` it reaches every
run of the turn, whatever row it works on, for an outage that covers a whole
coordinator. The option is refused without `--outage`.
A claim a turn passes on without `--work-claims` (its own `DCFS_WORK_CLAIMS`)
arrives row-scoped: `admission_policy.row_scoped` drops the scope, so only
`--outage-scope coordinator` on the sending command gives a coordinator scope.

`tell.py Main MESSAGE` (any case; F972, Main 516) reaches Main's session
unprompted, not a foreman's. It queues the message in Main's inbox
(`main_inbox.py`, `~/.cache/dcfs/main.inbox/`, beside the wake log), prefixed
`Erlang (foreman-20) to Main: `, the sender being the foreman of
`DCFS_DISPATCHER_STATE` through the efforts roster, or `unknown`;
`--from NAME` names a sender that is no foreman (`deferred_launch.py` sends
as `deferred sweep`). If no drainer holds the inbox's lock, tell starts one,
detached, without `DCFS_DISPATCHER` and `DCFS_DISPATCHER_STATE` (a foreman's
turn sets them to its own session), and exits: it waits on no send (Main
657: "do as foremen's inboxes already do"). Exit 0 means queued; exit 1
means the message could not be queued, and then it belongs in the turn
text. The drainer sends it through `wake_orchestrator.py`'s switch route
("wake_orchestrator", below). `tell.py Main` without a message is a sweep:
it starts a drainer if messages wait and none holds the lock. It needs no
efforts roster.

### The live reader (`tell.py --hook`)

```text
python3 -I tools/agents/tell.py --hook prompt|stop|watch|end [--state-dir DIR]
    [--efforts FILE]
```

The hooks are in `.claude/settings.json`, the hooks block of
`docs/plan/notes/live-reader-hooks-2026-12-01/hooks.json`, added by Main on
russ's word (2026-12-04: "Yes go ahead and edit settings.json";
`docs/plan/notes/live-reader-hooks-2026-12-01.md`); no worker writes a
settings file (Main, 2026-12-01). Every Claude Code session of the repository
runs them, with main's copy of `tell.py`, an interactive session only once
restarted. Each reads
the hook's JSON on stdin and ends at once, having made no file and printed
nothing, unless the input's `session_id` (Claude Code hooks reference,
https://code.claude.com/docs/en/hooks, "Common input fields": "Current session
identifier") is a non-empty string that the session file of a coordinator of
the efforts table, marked interactive, names as its `session`. russ's own
sessions, Main's, a headless turn and a worker are no such session; an input
with no `session_id`, one that is not JSON and a table that cannot be read
fail closed. The design is the model `formal/foreman_inbox_live.tla`
(`formal/README-foreman-inbox.md`, "The live reader"). Each command also
fails open before Python starts: it leaves with exit 0 when the computed
script path names no file (`CLAUDE_PROJECT_DIR` unset, a tree without
`tools/agents/tell.py`), so `python3`'s own "can't open file" exit 2 never
blocks a prompt or a Stop; the prompt, stop and end commands turn any
non-zero exit into 0, and `watch` passes exit 2, the wake, and turns every
other status into 0
(`tools/agents/tell_test.py:test_the_tell_commands_fail_open_before_python_starts`).

- `prompt` (UserPromptSubmit) and `stop` (Stop) are the readers. Each takes
  the session lock `STATE.lock` without waiting (a drainer that holds it reads
  instead), deletes the batch the last reader gave the same CLI process (its
  model has read it: the CLI runs the next hook only after), and gives every
  message still queued: at UserPromptSubmit as `additionalContext` ("String
  added to Claude's context alongside the submitted prompt", hooks reference,
  "UserPromptSubmit decision control"), at Stop as
  `{"decision": "block", "reason": ...}` ("prevents Claude from stopping"; the
  reason "Tells Claude why it should continue", "Stop decision control"). A
  Stop hook gives nothing while `stop_hook_active` is true (the CLI already
  continues for a Stop hook; it overrides a block after eight in a row, "Stop
  input"): what came
  meanwhile waits for the watcher. The batch and its CLI process (pid and
  start time, man 5 proc) are recorded in `STATE.hook` and its names in
  `STATE.mark`: a CLI that exits before the next reader leaves them queued,
  and the next reader, of a new CLI or a drainer, gives them again tagged "may
  repeat one you already read".
- `watch` is an `asyncRewake` hook at SessionStart, UserPromptSubmit and Stop
  ("runs in the background and wakes Claude on exit code 2"; "wakes Claude
  immediately even when the session is idle", hooks reference, "Run hooks in
  the background"). One watcher per session holds a write lock on all of
  `STATE.watch`, an open file description lock (`F_OFD_SETLK`; man 2 fcntl,
  "Open file description locks (non-POSIX)"); a second leaves at once. tell's
  probe takes no lock: `F_OFD_GETLK` reports the watcher's lock and places
  none, so a watcher that starts while tell looks still runs (the model's
  known bug `probeLock` is a probe that took the lock). It blocks on an
  inotify watch of `STATE.inbox/` and of the state directory, and a pidfd of
  its CLI (man 2 pidfd_open), with no timer but its deadline (the CLI's kill
  at the hook timeout cannot signal it). When a message waits that no batch
  holds, it records the wake in `STATE.watch.fired` and exits 2 with a line
  that names no message; the woken turn's Stop hook gives the messages.
- What ends the watcher, so that it never outlives its session: its CLI's
  exit (the pidfd); the end of its session while the CLI lives on, at `/clear`
  or `/resume` of another session (`end`, below); a message to wake for; and,
  last, a minute before its hook timeout of 14 days (`WATCH_TIMEOUT`, under the
  24.8 days a JavaScript timer holds), which the CLI enforces on an
  `asyncRewake` hook ("Run hooks in the background"). The hooks reference says
  nothing of killing a background hook when an interactive session ends, so
  the watcher does not rely on it. It lets go of `STATE.watch` before a last
  look, so that a message sent by a sender that saw the lock held is not
  missed. A watcher that starts removes `STATE.watch.fired`: the wake it
  records was served, by its turn's Stop hook, or no watcher could start.
- `end` (SessionEnd: "Runs when a Claude Code session ends", with the reasons
  `clear`, `resume`, `logout`, `prompt_input_exit` and `other`, hooks
  reference, "SessionEnd") ends the watcher of the same CLI process: the
  watcher names itself in `STATE.watch.owner` (its CLI and a random nonce),
  and `end` writes that nonce to `STATE.watch.end`, which the watcher sees
  through inotify. A later watcher of the same CLI, after `/resume` back into
  the session, has another nonce and is not ended by it.
- A watcher at UserPromptSubmit or Stop runs beside that event's reader and
  may list the inbox before the reader's batch is recorded: it then wakes a
  busy CLI for messages it is being given, which costs a short turn and
  loses nothing.
- An interactive session runs the hooks only once
  restarted (`claude --resume ID`, without `--fork-session`, keeps the
  `session` that STATE names).

## liveness_stall

```
python3 -I tools/agents/liveness_stall.py --repo MAIN --lanes-dir DIR \
    --records DASHBOARD_DIR --snapshot FILE --roster FILE --out FILE \
    [--main-ref main]
```

Classifies each foreman of a roster from evidence only (F548). The roster is a
JSON list of `{"name": ..., "lanes": ["5", "9.gcl"], "mode": ...}`; `mode` is
absent, `interactive` (russ's own session, reported `alive`, never stalled),
`paused` or `retired`. For each lane it reads the checked-out branch's tip, the
verdict records of the tip's tree (`review_verdict`: the deciding reviewer has
recorded and the latest round of every recorded role is MERGE or NITS-FIXED),
whether the tip is an ancestor of main, the process table (`/proc/PID/cmdline`,
or `--proc DIR`: a running `foreman.py STEP LANE BRANCH PROMPT_FILE`, read by
`dashboard.parse_foreman_argv`, or `foreman launch --lane=DIR`, whose lane
directory is the lane's, `lane-1` never `lane-14`) and the snapshot of the
previous check. A
foreman is:

- `moving` only for a live run on one of its lanes, a new commit on a lane's
  branch since the snapshot, or a branch landed since the snapshot;
- `stalled` when none of those holds and a lane has a MERGE-class verdict whose
  tip is not on main;
- `idle` when none holds and nothing waits to land.

`escalate` is true when a foreman is stalled at two consecutive checks (checks
are counted, not time). The report (`--out`) has `checked_at` and one entry per
foreman (`name`, `state`, `escalate`, `stalled_count`, `note`); every word of a
note is made from this check's evidence, and nothing is carried over from an
earlier `liveness.json`, so a roster's own `note` or `state` is ignored. The
snapshot (`--snapshot`) keeps each lane's branch, tip and whether it was landed,
main's tip and each foreman's stalled count. A lane that is no directory, a
record or snapshot that cannot be read, or a roster that is no list is an error
(exit 1, nothing written): no answer is not idle. The dashboard's liveness
collector accepts the states `idle` and `stalled`, requires `escalate` to be a
boolean and lists a foreman whose `escalate` is true among the escalations.

## liveness_scan

```sh
python3 -I tools/agents/liveness_scan.py [--cache-dir DIR] [--dry-run]
```

The scan behind foreman_session's after-send and after-batch hook
(docs/plan/notes/liveness-scan-2026-11-07.md). A finding is reported to its
owner once when its state starts and once when it ends, never while it
lasts. It writes `liveness_waiting.json` to `$DCFS_DASHBOARD_DIR` (default
`~/.cache/dcfs-dashboard`) when that directory exists:
`{"waiting": [{"foreman", "reason", "at"}]}`, the deferred coordinators with
unread work. Nothing reads it yet (F1274). `--dry-run` prints the findings as
JSON and sends and kills nothing.

## admission

```
python3 -I tools/agents/admission.py check (--pool NAME | --model MODEL ...) --priority N \
    [--turn cold|warm] [--job-kind KIND] [--running PROVIDER_OR_MODEL ...] \
    [--running-from-proc ROOT [--exclude-pid PID ...]] [--hold-slot] \
    [--pools FILE] [--history FILE] [--now WHEN] [--availability FILE] \
    [--chains FILE] [--deciding] [--api-ledger FILE] \
    [--coordinator NAME [--classes FILE]] [--work-priority N] \
    [--work-claims JSON] [--reservations FILE] \
    [--reservation-id ID] [--reservation-owner OWNER] \
    [--join-set [--launch JSON]]
python3 -I tools/agents/admission.py reservation-report [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py reservation-complete --reservation-id ID \
    [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py reservation-failed --reservation-id ID \
    [--reservation-id ID ...] [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py reservation-hold --reservation-id ID \
    [--running-from-proc ROOT] [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py decide \
    [--event reading|run-end|cancel|start-failed|reset-token|request] \
    [--reservation-id ID] [--running-from-proc ROOT] \
    [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py waiting [--running-from-proc ROOT] \
    [--reservations FILE] [--now WHEN]
python3 -I tools/agents/admission.py cancel ID [--running-from-proc ROOT] \
    [--reservations FILE] [--now WHEN]
```

Whether a job or a coordinator's turn may start now (F430, F494, F1276).
Exit 0 and `admitted`, or exit 1 and the reason on stderr; a plain `check`
adds a second line naming the pools open to a worker's job now (F1309): a
pool under its line, with a slot free, whose providers and routes are not
all marked exhausted (the marks of `model_chain.py`), and beside no pool of
the same provider or route that refuses. A third line names those of them
that no meter reads, which have no line and stay open until a refusal marks
their provider; marks that cannot be read are said, and no pool is named.
Each pool of the job is asked three things: its concurrency limit, one
screen at a time on a pool no chain draws, and the one quota rule, the
pool's latest meter reading against its line ("The quota rule" below;
[the rule](../../docs/rules/process/pace-claude-quota.md)). Nothing is
priced or reserved in points, and no job is exempt. `check` decides at
dispatch and never stops a running job. `foreman.py` asks it
(`--admission-cmd`) about the run's
model_chain entries, the worker's and the review's when the run reviews
(`max/NAME` for the claude backend, `agy/NAME` for agy, `provider/model`
for opencode): a run that may not wait (`--no-defer`) or a sweep's
re-run (`--deferred-id`) once per entry, and a run that may wait once
for the whole job, by `check --join-set` with `--model` repeated
(below); a run the starter started (`--reservation-id`) asks only, with
`--detach`, to hold its reservation (`reservation-hold`, below), and
completes it at its end. `--model` checks every pool the
entry's provider is in.
`--model` may be repeated: a job of several models is one entry and one
reservation, each model judged by its marks (a no-answer of any model is
judged first, and a mark does not hide it), drawing every pool any of them
draws; a model named twice is one model; it says `admitted: MODEL` for each;
`--running-from-proc` counts the running foreman processes, one job each
whatever its models, leaving out `--exclude-pid` (foreman passes its own pid
and its parent's). foreman.py does not start the job when admission
refuses it. A call into admission has no bound (F1305): it waits for the
ledger's lock, however many joins hold it in turn. The run is refused,
exit 2, when admission exits 0 without the line `admitted: ENTRY`, and
when it exits 3 (`NOT_CAPACITY`: a file it cannot read, a poisoned ledger,
an `api/` model of no pool, an unknown pool). Those checks are asked by a run
under `--no-defer`, which is refused, exit 2, when admission exits 1 (a pool
is full), and by a sweep's run of a record (`--deferred-id`), which then
rewrites its record's reason and exits 4. Any other run (F1100) asks once,
by joining admission's waiting set for the job: one `check --join-set` of
every model of the job, asked as the checks are, with `--launch`, the record
a deferred launch would keep less its id, reason, entries, pools and times
(`deferred_launch.launch_object`). The join and the set's decision are one
transaction. Refused, the run exits 4
printing `foreman: waiting as entry ID: REASON` and writes no deferred
record; the job starts when a decision admits the entry. Python exits 1 on an
uncaught exception too, so a join's exit 1 waits only with admission's line
`admission: waiting as entry ID: REASON`, on any line of its stderr, and a
cancel's exit 1 says the entry is gone only with the line
`admission: entry ID is gone: ...`; else each is no answer. A join whose
decision admits
the job goes on with its reservation. A join that gives no answer, or
raises, is withdrawn by one `admission.py cancel ID`, with the
`--running-from-proc` the checks read, which removes the entry whether it
waits or is reserved for nobody or for this run, and nothing is released
after it (`formal/admission_join_withdraw.tla:Withdraw`, Variant
"tombstone"): the run is refused, exit 2. When a starter holds the entry's
reservation, the cancel leaves it (exit 4), and when a decision served the
entry and its reservation has gone since (exit 5: a failed start, its
holder's end or completion), the job started, or its start failed: after
the start-failed event the starter tells the launcher and no record is
left, and after a later check's capacity refusal the job waits as a
deferred record. Either way the run exits 4 waiting as the entry. When the
cancel gives no answer, or raises, the run exits 3 (a raise goes on as the
join's own error), saying that the entry may still be served and that
`admission.py waiting` lists it. A sweep's run of a record
(`--deferred-id`) still rewrites its record (below). A run the starter
started on an admitted entry carries `--reservation-id ID`: it asks
admission no check (with `--detach` it asks once, to hold its
reservation, `admission.py reservation-hold`), and the reservation is
released, as a failed start, on every way out before the job starts.
Once a job starts, its end, whatever
it is, completes each reservation it holds
(`admission.py reservation-complete`), which frees its slots; a
reservation left open would be failed once its holder exits. A
record such a run leaves on one of foreman's own refusals has no
`--reservation-id`, so its re-run asks admission again. Foreman's parser takes
the exact spellings only (`allow_abbrev=False`), so an abbreviation of the
flag (`--reservation`) is refused. Foreman names each check's
reservation (`--reservation-id`) before it asks. When a run ends before its job
starts, by a refusal (a later
model's check, the meters, the Go reserve, a cancelled deferred launch, a
branch that holds commits), by a check that gave no answer or by an
exception, foreman passes the keys of every check that did not refuse (exit
1, which reserves nothing) to `reservation-failed`, which releases those
reservations in one transaction and claims no waiting work (F1226;
`foreman.py:Unstarted`, the cleanup of that state). It exits 0 once the
release is recorded, and exits 3 when the ledger cannot be read or named,
as `check` does: nothing is released then. A pools
file named by `--pools` or `$DCFS_POOLS` must exist: a
missing one is no answer, not "no pools". Only the default file may be
missing; the seed pools then stand. Every time admission reads names its
timezone, as `2026-11-04T12:00:00Z` does: a `--now` without one, or
empty, is no answer and exits 3 (`NOT_CAPACITY`) for every command, and a
reading whose `when` or `resets` names none cannot be read. Only an absent
or null `resets` is no reset, and a history that is not a list of readings
is no answer.

### Opt-in waiting set

`check --join-set` joins the request and decides the entire waiting set in
one reservation-ledger transaction. It prints the usual `admitted:` and
`reservation:` lines and exits 0 if this request is reserved; otherwise it
exits 1 with `admission: waiting as entry ID: REASON` on stderr. Checks
without the flag join nothing, and count the slots the set's open
reservations hold as a decision does, releasing the reservations of dead
holders first
; a session's turn
and a deferred record's run ask so, outside the set's order: neither is
an entry yet (row F1100). A foreman.py run that may wait asks by its join
(above); none of these commands starts a reserved job:
`deferred_launch.py sweep`'s `start_admitted` starts each reserved entry
(below).

`decide` reserves every entry that fits, printing `reserved: ID` per entry
on stdout and its event kind on stderr. A failed start is released with
`decide --event start-failed --reservation-id ID`: its slot goes before
the walk. A turn's reservation
is its drainer's, which may be running on it, so the event leaves it and
says so on stderr.
`waiting` reads the ledger without a lock or write, printing entries in
walk order with refusal reasons, blocking ids, or `fits now` for work a
decision would reserve. `cancel ID` removes waiting work under the lock,
or its open reservation when no process or the caller holds it, exiting 1
when there is neither, 4, leaving it, when another process holds the
reservation, and 5 when a decision served the entry and the reservation
has gone since; a caller can then ask `decide --event cancel`. The caller
is cancel's parent process, read under `--running-from-proc`; one that
has gone holds nothing, and cancel still removes what no process holds.
`reservation-hold --reservation-id ID` makes its parent process, read the
same way, the holder of the open reservation ID, whoever held it, and
exits 1, saying so and stamping nothing, when ID is completed or gone
(`formal/admission_holder_release.tla:Stamp`); a caller or ledger that
cannot be read is no answer, exit 3. All use the same `--reservations`
file as `check`. `--now` is a replay time that names its timezone, not a
timestamp retained in a waiting request.

The optional ledger keys are `waiting` (entry id to entry), `arrivals` (the
nonnegative integer last arrival assigned) and `served` (entry id to the time
its mark ends): a decision that reserves an entry marks it served in the same
transaction, and the mark outlives the reservation by seven days
(`EVENT_RETENTION`), so that a cancel after the reservation went answers
exit 5, not 1. A cancel judges the mark at its
own time (`--now`, or the clock), so a mark past its end answers 1 even
before a check or decide drops it. Old ledgers read as an empty set
with counter zero. Each entry has `owner` (the coordinator name,
else reservation owner), `kind` (`turn` with `--turn`, else `launch`),
immutable `arrival`, `created_at`, `pools`, and `argv` (check arguments
with `--now`, `--join-set` and `--launch` removed and `--reservation-id ID`
present). A launch joined with `--launch JSON` also has `launch`, what its
starter needs to start it, and its reservation keeps it: `argv` and `cwd`
(foreman's command line and its absolute working directory), `notify`,
`env`, `step`, `parent` and `sources` (entry to `chain` or `explicit`, or
null), as in a `deferred_launch.py` record. `env` holds only names of the
five in `deferred_launch.py`'s `LAUNCHER_ENV`, none a credential, with
`DCFS_DISPATCHER_STATE` an absolute path and `DCFS_WORK_CLAIMS` JSON. The
session UUID in `DCFS_DISPATCHER` grants nothing by itself, it is already
kept under `~/.cache`, and the ledger is a local file on the same machine.
A launch object on a turn or on a reservation of no `launch` kind, or of
any other shape, is refused, and so is a `--launch` that is no launch
object (`null` included): exit 3, nothing written.
Rejoining an id updates its work but keeps its arrival and creation time;
a rejoin without a launch object of an entry that has one is refused
(exit 3), since it would drop it.
Reserving it removes it in that same transaction. Set reservations also
retain `slot_pools` and `kind`, so pending work holds a slot even on a
zero-window pool; completion frees its slot, independently of meter
coverage.

New set reservations record `holder` with the launcher's pid (the parent
of `check` or `decide`) and `start_time`, field 22 of `/proc/PID/stat`.
Every `decide` and `check`, with `--join-set` or without, releases
uncompleted reservations whose recorded holder is missing or has a
different start time, before the walk or the judgment in the same
transaction; without
`--running-from-proc` the holders are read in `/proc`.
Fail releases reserved work only: a reservation whose id a running
foreman carries (`--reservation-id ID`) is kept after its holder exits.
A running foreman is the started job of the reservation whose id it carries,
or of the one it holds (a join admitted at once runs with no
`--reservation-id`), so the job and its reservation take one slot.
The holders are read before the running foremen, so a starter that
launches its job and exits between the two reads cannot lose the job's
reservation (`formal/admission_holder_release.tla:RunningKept`),
provided the starter does not exit between its job's fork and the
job's exec: a job counts as running only once the scan sees a
`foreman.py` carrying `--reservation-id`, which is after the exec.
F1100's starter (`deferred_launch.py sweep`, below) starts the job
through `subprocess.run`, which waits for the exec and then for the
foreman's exit; `subprocess.run` starts it with `Popen`, and `Popen`
returns only after the child's exec (CPython v3.12.3, `Lib/subprocess.py`,
`Popen._execute_child` for POSIX: "Wait for exec to fail or succeed").
A shell's `&` followed by the shell's exit does not wait, and loses the
reservation
(`formal/known_bugs/admission_holder_release_exit_before_exec.cfg`).
A join does so before its judgement, and drops completed reservations,
as `check` does, so it may reuse the id of a dead holder's or a completed
reservation.
A join's walk records its caller as the holder of the join's own id
only. Another entry it reserves has a null holder, which no holder check
releases (only `start-failed` naming it does), until the next `decide`
claims it for its own caller and prints it among the `reserved:` lines,
so that caller starts it (F1202). Until then it holds its slots, so a
join that waits can leave work reserved for a `decide` to
start. The ledger format gained the null holder with this (F1202), on a
set reservation only; a reader older than it refuses the whole ledger
("invalid reservation holder").
There is no start timeout: a live holder keeps its slot. Old reservations
without a holder keep their existing behavior. `--running-from-proc ROOT`
selects the process tree for holder checks as well as running-job counts;
otherwise holders are checked in `/proc`. A running foreman's
`--reservation-id ID` identifies its ledger copy, so the slot is counted
once. The concurrency limit
counts the process by its provider, so the reserved slot it reads is
dropped on a pool of that provider; the one-screen check counts a running
screen on a pool it draws, so the slot that check reads is dropped there
when the job is a screen. Elsewhere the slot stands for the job. A
foreman process in `/proc` that holds and carries no open reservation,
one not yet admitted or one deferring, holds no slot: simultaneous
launches on a pool of one slot admit exactly one
(`formal/admission_one_slot.tla`, F1241). A run that may not wait
(`--no-defer`, or one a sweep starts) is admitted by a plain `check`
under a key its foreman keeps to itself; foreman passes `--hold-slot`,
so that reservation holds the job's slots with the foreman as its
holder, until the foreman completes or fails it or dies. The asking
foreman's other keys, those whose holder is its identity (pid and start
time), hold no slot against its own check, and a foreman holding
several keys counts once. `--running` is counted as given. Every other
count of running foremen has the same one rule (F1260): the one-screen
check counts only the screens an open reservation started, and the
model chain's pick (`admission.pick_view`), the sweep's idle tells
(`deferred_launch.py`) and foreman's cap of two Go jobs
(`GO_MAX_JOBS`) count only the foremen that carry an open reservation or
are its holder, so a launch not yet admitted, or deferring, takes no
place in any of them. Admission reserves a Go run before foreman judges
the cap, so the cap counts only the Go foremen whose open reservation
was reserved before the run's own: the first two reserved start and
the next waits (`capOrdered` in the model). The order is the number
`Ledger.reserve` gives each new reservation under the ledger's lock
(`serial`, from the ledger's count `serials`), not the clock, so a
clock stepped back reorders nothing; a key made before reservations
were numbered is older than every numbered one. A holder is known by
its pid and start time alone (`holder_identity`), in every count. A
missing ledger is an empty one. The sweep counts every
foreman when there is no HOME or the ledger cannot be read or is not a
ledger object; the Go cap counts every Go foreman when the run holds
and carries no open key, which covers no HOME, a missing ledger and
one that cannot be read, so the cap still holds.

The walk is `admission.decide`: live inherited rank
(`admission_policy.inherited`: `--work-priority`, else the coordinator's
class, else `--priority`, raised by a live work claim), then arrival, with
no kind tier. A join, `decide` and `waiting` judge an entry alike, with one
judgement whose outcome is one of three: it fits and is reserved; it waits
(a pool refuses it, or a model of it is marked); or it has no answer. No
entry waits behind another: each is judged by its own pools, and the walk's
order decides only which of two entries takes a pool's last slot. Whether
an entry has an answer is judged once, before the walk, and an entry
without one walks after every entry with one, whatever its rank. An entry
has no answer when its judgement before its pools refuses (unreadable
marks, a refusing API ledger, an `api/` model of no pool, an unknown pool)
or when any of its pools cannot answer, a model mark notwithstanding: a
concurrency limit that is not a count (a whole number at least 0, or inf
for none), or a reading whose time, points or reset cannot be read. A join
(`check --join-set`) with no answer prints `admission: no answer: DETAIL`,
exits 3 (`NOT_CAPACITY`) and writes nothing. An entry already stored with
no answer stays waiting with the reason `no answer: DETAIL` and is never
admitted.

### The quota rule

`admission.quota_refusal` judges a pool by its latest reading, taken at or
before now, whose window has not ended; a pool with no such reading has
used none of its window and admits. A reading at 100% refuses until the
reset. A pool whose window is a week or longer (kind `weekly` or `monthly`;
`period_hours`, else `window_days`, else 168 hours or 30 days) has a line:
99% (`LINE_END`) times the share of the window gone. A job is admitted
while the reading is at or under the line; a coordinator's turn (`--turn`,
or a `--job-kind` that starts with `turn/`) and a deciding review
(`--deciding`; `admission.waited_on`) while it is at or under the
line plus its allowance (`coordinator_allowance`: 10 points, 30 until
2026-12-04T08:00Z, `RAISED_ALLOWANCE`), never past 99%. A refusal says when
the line reaches the reading. Such a pool whose reading is more than a day
old, or whose readings cannot be read, refuses its own jobs and no other
pool's. A shorter window (five-hour, daily) and a pool with
`window_seconds = 0` (one metered only by availability marks gets it,
`zero_windows`) are not paced. A refusal is a capacity refusal, exit 1.

Every decision of `check` and of the waiting set (an entry when it joins
and when it is served) is one JSON line of
`~/.cache/dcfs/admission_decisions.jsonl` (`admission.decision_row`,
`record_decision`): the time, whether it was admitted, the reason, whether
it is a job, a turn or a review, its owner, and each pool judged with its
reading, line and limit. The log is a record and changes no decision.

### The reservation ledger

`admission_reservations.transaction` holds one lock across reading the
ledger, judging every pool of the job and writing the reservation. The
default shared file is `~/.cache/dcfs/admission_reservations.json`;
`--reservations` selects a file for an isolated installation or test. A
write failure never reports an admitted dispatch.

Admission prints `reservation: ID` after its `admitted: ENTRY` lines.
`--reservation-id` names the reservation; an open one under the same ID
with another owner or provider is refused. Without it the ID is a fresh
UUID. `--reservation-owner` names the work for reporting, otherwise the
coordinator or the models or pool do. A reservation holds its pools' slots
and nothing else: a plain `check` writes one only with `--hold-slot`, a
join's entry gets one when a decision reserves it, and completion, a
failed start or its holder's death ends it. The ledger still reads the
`charges`, `meters`, `turns`, `exemptions` and `breaches` of a ledger
written before F1276, and expires each charge at its window's end; nothing
writes them or reads them for a decision.

`reservation-report` reads the ledger, drops what has expired in memory
and writes nothing: it takes no lock and creates no file
(`docs/plan/notes/f1053-reservation-report.md`). It prints JSON with the
open reservations and what the ledger still holds of those older fields.

`--coordinator NAME` gives the job the class of that coordinator
(`config/priority_classes.toml`, keyed by the efforts roster's names; a name in
no list is class 3), a fallback rank in the waiting set and nothing else.
Explicit `--work-priority` or live `--work-claims` take precedence. A table
that cannot be read is no answer (exit 3).
`foreman_session.py` passes the name of the coordinator it drains for, or
`unknown` (class 3) when the roster does not name it; `foreman.py` passes
the name of the coordinator in `DCFS_DISPATCHER_STATE` the same way and
nothing without one. The class
travels by priority inheritance (Main, 2026-11-10, msg 272): a deciding
message takes the class of the coordinator that sent it: the queue records
the sender on the message file (the `user.dcfs.sender` attribute, from the
sending session's own `DCFS_DISPATCHER_STATE`; Main, msg 302), so the text's
head no longer names the sender, and a message with no recorded sender
inherits nothing. A turn that reads Gray's GATE asks admission as Gray even
in a class-3 coordinator's turn (Kleinrock's)
(`foreman_session.turn_coordinator`), and the launches that turn starts carry
`DCFS_COORDINATOR` into `foreman.py`'s ask and into a deferred launch's
record. The sweeps go by class too, strictly and without aging (an aging step
is a timer, and class 3 earns its place by unblocking class 1, which then
inherits class 1): `dashboard_lanes.py sweep-deferred` starts the sweeps of
the deferred coordinators class 1 first, the coordinator deferred first within
a class (`since` in STATE.deferred, kept over later refusals; a deferral that
says no time last), and `deferred_launch.py sweep` gives a bucket's one start
per sweep to the class 1 launch before an older class 3 one
(`launcher_class`). The order changes which sweep starts first, by
milliseconds. `priority_class.py` retains the class table's reader.

Claims are structured `owner`, `priority`, and optional `pool`, `points`,
`expires_at`, `remaining_service_seconds`, `outage` and `scope` metadata
(`admission_policy.claims`). Blocking inbox messages carry
`user.dcfs.work_claims`; turns preserve them in `DCFS_WORK_CLAIMS` before
acknowledgment, and forward them to later prerequisites and launches
(`admission_policy.run_work_claims` drops an outage claim of a row the run
is not for). Message text cannot donate claims. A live claim gives its
priority to the job's rank; an expired claim, or one whose remaining
service does not fit before its expiry, gives nothing. A claim exempts no
job from any check.

Coordinator drainers give each admitted batch a fresh reservation ID and call
`admission.py reservation-complete --reservation-id ID` once: at the batch
turn's first `result` for a Claude CLI, which may live on for hours holding a
wakeup (Main 666), else after its CLI ends. Batches streamed into a live CLI
later, and the turns its wakeups start, are neither admitted nor reserved.

### deferred_launch.py: a full pool defers a launch, it does not refuse it

A capacity refusal says the job is fine and the pool is full: the weekly or
five-hour windows (Gemini, Claude, agy, Go, Plus), the Go cap and reserve, the
Workers AI day, the OpenRouter balance and day and the DeepSeek balance.
Admission's exit 1 is one too, but a run that may wait (no `--no-defer`) and
is not a sweep's joins admission's waiting set instead, exits 4 and leaves no
record (see [admission](#admission)); a `--no-defer` run is refused (exit 2),
and a sweep's run rewrites its record's reason (below).
On the other refusals `foreman.py` by default exits 4 and leaves a record in
`~/.cache/dcfs/deferred-launches/` (`--deferred-dir`): the argv to run again
(without `--detach`), the model_chain entries and their providers, the reason,
when it was deferred, the launcher's `DCFS_DISPATCHER*` environment and its
notify command (`--notify`, default the `--wake-cmd`, so the launcher that
`DCFS_DISPATCHER_STATE` names). A refusal of the input or the brief (a bad
flag, a dirty main checkout, a brief that names the main checkout, a lane
with commits), a price refusal, a meter that cannot be read (OpenRouter,
DeepSeek) and admission's `NOT_CAPACITY` stay exit 2, and so does every
refusal under `--no-defer`. A record has no expiry. It ends when the job
starts, when a "chain" entry is on no model chain (the launcher is told;
each entry is recorded "chain" when the chains list it at the deferral,
else "explicit", a screen's Cloudflare or :free model, F839),
by `deferred_launch.py cancel ID` (the launcher is told), when its re-run is
refused for good or crashes (the launcher is told), or when a sweep cannot
start it (the launcher is told). A re-run that finds its record gone, at
the start or after its checks, is cancelled: it is refused with exit 2.

`deferred_launch.py sweep` walks the records oldest first and, for each quota
bucket, starts at most one: the job's argv again with `--detach` (so it has
its `run.log` and `run.pid`) and `--deferred-id ID`, in the launcher's
`DCFS_DISPATCHER*` environment and otherwise in the sweep's own (the
dashboard unit's `PATH`, `DCFS_MAIN_REPO`, `DCFS_POOLS`), which may differ
from the launch's. The record is marked tried first and left
alone for `CLAIM_SECONDS` (600), which covers the usual wait of the run for
admission, so a second sweep does not start it again meanwhile. The claim is
no bound on that wait (F1305: a call into admission waits for the ledger's
lock with no bound), and a run that waits longer may be started a second
time. The job still starts once (`formal/deferred_record.tla`): the run that
removes the record starts the job, a run that finds the record gone is
refused as cancelled, and neither a sweep's claim nor a refused run's reason
is written over a record removed meanwhile (the folder's lock, `LOCK`, is
held from a record's load to its write, and over the removal). A run a
sweep started removes its record when it passes every capacity check, and
rewrites the reason when it is refused again. A
pool that has been removed from `pools.toml` admits the model (a model of no
pool is admitted, an `api/` model of no pool is not: admission exits 3 and
the run is refused), so the next sweep starts it. A re-run whose record was
cancelled meanwhile is refused (exit 2) and records nothing; a re-run that
is refused for good or crashes ends its record and wakes the launcher once;
a re-run that is deferred again does not wake the launcher. `list` prints
the records.

Before the records, the sweep is the starter of admission's waiting set
(F1100, `start_admitted`): it runs `admission.py decide`, which reserves
the waiting entries that fit with the sweep as their holder, and starts
each reserved launch from the launch object its reservation keeps: the
argv with `--detach --reservation-id KEY`, in the launch's `cwd` and its
`env` over the sweep's own environment. That foreman stamps itself as
the reservation's holder (`admission.py reservation-hold`) before it
starts its detached run, so a sweep that dies (a SIGTERM, which the sweep
does not handle, a SIGKILL) leaves the key a live holder; a refused hold
starts nothing and exits 2. The sweep waits for that foreman to exit
(`formal/admission_holder_release.tla`, Variant "relay"), and prints
`KEY\tstarted`. A start that exits nonzero or cannot run, and a launch's
reservation that keeps no launch, is
`decide --event start-failed --reservation-id KEY`, which releases the
reservation and decides again (what it reserves is started in turn); then
the launcher is told, through the launch's notify command, whether the
reservation was released or that decide gave no answer. A notify command
that cannot run is said on stderr. A turn's reservation is its drainer's:
decide leaves it with no holder, and the sweep does not start it but
prints `KEY\tleft to its drainer`. A decide with no answer starts nothing
and is said on stderr. If the sweep unwinds (an interrupt, an error),
the launches' reservations not yet started, or whose start failed, are
released (`admission.py reservation-failed`), and a turn's is left to its
drainer, which may already be running on it (with admission's ledger
unreadable none is released); the one in flight and those started
are not, since their foremen may have stamped themselves and started the
runs that carry them: the holder release
(`admission_reservations.py:Ledger.release_dead`) fails each once its
holder has gone, unless a running process carries it. The sweep
reads admission's ledger for the records after this decision, which
writes it.

A record's buckets (F974) are the pools admission charges its entries to
(`admission.pools_of` over admission's pools file, `DCFS_POOLS`), so pools
drawn together block together: agy's Flash and Carbon share the Gemini week
and five-hour pools, and an agy Opus launch, of the Claude/GPT pools, does
not hold them. An entry no pool charges keeps its provider's turn. When the
pools file cannot be read, or holds tables its readers cannot index (each
`[[pool]]` needs a string `name`, and `routes` and `providers` are lists of
strings) or a `window_seconds` that is not a number of seconds at least 0,
admission refuses every launch as no answer, so the sweep starts nothing and
exits 1, said on stderr. The sweep keeps on a record what it read of
admission's inputs for its buckets when it tried it (`bucket_state`, from
`pools_history.json` and `admission_reservations.json`): each pool's table;
its latest reading's use and reset, whether the reset has passed and whether
the reading is within admission's day (`STALE`), and the reading's time
while a charge to the pool has completed (a newer reading may release it);
and the reservations charged to it, with whether each one's window has
ended. A record refused since with that unchanged gives up its turn: it is
tried after the other records, `unchanged` when one of them took its bucket,
and still tried when none did, since a paced pool's line moves with time
alone. Such records are tried by class, then within a class the one refused
longest ago first, so each has its turn in rotation within its class; a
class 3 record refused earlier never takes a class 1 record's turn. A bucket
that is no pool, or a history or ledger that cannot be read, gives no state,
and the record is tried in its turn. `screen_driver.py`'s wait behind the
deferred launches uses the same buckets; without the pools file its launch
fails. A screen unit held until a time (a daily or quota limit's reset, or
the meter's hold) is deferred with that time as its `not_before` (F971, Main
519: a held screen is queued work like any other).

Idle pools (F971; russ's gap at 15:4x PST, 2026-11-15): before it tries the
records, the sweep tells of a pool that waiting work could run on and nothing
holds (`idle_pools`). A record waits when its `not_before` has passed, no
sweep is trying it and its last run was refused. Its pool is idle when the
foreman jobs that draw it (`/proc`, as `screen_refusal` reads screens) leave
room under its `concurrency` (`concurrency_refusal`), no reservation charged
to it is open and no reading before its reset shows it spent; a free pool
(a zero window: Yubaba, NVIDIA, Cloudflare) from its renewal, and a
perishable one (MiniMax's windows, Main 515) only in its last `ramp_hours`
before its reset, by a fresh reading. The record's notify command is told
once per record and episode (a renewal starts another, and so does a sweep
that sees fewer jobs on the pool than the sweep before, even with one still
running; a job that starts and ends between two sweeps, or ends as another
starts, is not seen; `.idle-told.json` in the records' directory), and the
sweep prints `ID<TAB>idle POOL`. The notify command is started detached and
not waited for, as a run is started again; its result was never read. A
record with no notify command belongs to Main (Main 514): its line is queued
in Main's inbox through `tell.py Main` (F972), which returns once it is
queued, and goes to the sweep's stderr, which the refresh unit's journal
keeps and no one reads, only when it could not be queued.

The sweep is run by
`dashboard_lanes.py sweep-deferred`, which the `ExecStartPost` of
`dcfs-dashboard-refresh.service` calls (F653), when a record is left or
admission's ledger holds a waiting entry or a launch's unclaimed
reservation (one it cannot read is said on stderr). That unit is a oneshot
with `KillMode=control-group`, which
kills what is left in its cgroup when it ends, and `start_new_session` stays
in the cgroup. Under a unit (systemd sets `INVOCATION_ID`) the sweeps start
through `systemd-run --user --collect --no-block` with `KillMode=process`
(`outliving_command`, `start_sweep`): a unit of their own whose end leaves
the detached runs and drainers the sweep started. The unit gets the user
manager's environment plus `PATH`, `HOME` and the sweep's `DCFS_*` variables.
From the timer that is all the sweep had: both units start from the
manager's environment, and the refresh unit file (outside the repo, read on
the host on 2026-11-09) sets only `Environment=PATH`. A `sweep-deferred` run
by hand under an inherited `INVOCATION_ID` loses its shell's other exports
(`OPENCODE_*`, `TMPDIR`, `LANG`, `TERM` and the like, which `foreman.py`
reads or passes to the sandbox). A `--scope` was tried and
lost the race with the unit's end. `sweep_unit_acceptance.py` is the host
acceptance check (docs/rules/process/host-acceptance-check.md) that a
detached grandchild outlives a oneshot unit; until F824 landed neither a
deferred launch nor a deferred coordinator was woken from the timer. A
foreman run's end starts one too (`--sweep-cmd`, below, says which ends),
and two sweeps can overlap: each holds the lock in the deferred folder over
the idle telling and the record walk, not over the waiting-set starter
(which works on admission's ledger and touches no record), so no record is
claimed twice
(`deferred_launch_test.py:test_two_sweeps_over_one_record_start_it_once`)
and no idle episode told twice
(`deferred_launch_test.py:test_a_sweep_holds_the_folders_lock_while_it_tells`).
`not_before`
holds a record until a time and is set by no caller yet.

- With `--model`, a live model_chain mark on the model's provider, on the
  model or on its variant refuses the job, named or picked (Main's rule for
  F430, 2026-11-05; a bare Claude name is the `max/NAME` entry, so a `max`
  mark covers it, and `agy/NAME` is covered by an `agy` or `agy/NAME` mark);
  the provider's `@non-deciding` mark refuses it unless
  `--deciding` (foreman passes it for a deciding review). An unreadable marks
  file is no answer and refuses.
- A pool's `target` and `reserve` are not read by admission. Its ramp keys
  are kept for `deferred_launch.py`'s idle tells: a local pool that sets
  neither ramp key takes both from the seed's pool of the same name; one
  that sets either keeps its own, and `ramp_hours = 0` turns the ramp off
  (`admission.seed_ramps`). An unreadable pools or history file is no
  answer and refuses
  ([fail-no-answer](../../docs/rules/process/fail-no-answer.md)).
- An `api/MODEL` job (provider `api`) is judged by the pool whose `providers`
  name `api`: the Anthropic API credit, by the quota rule like the others,
  from the Console's reading. The seed (`config/pools.toml`) carries that
  pool only
  for the case of no local file: a local `pools.toml` replaces the seed's pools
  as a whole (only the ramp keys are inherited, above) and must restate the API
  credit pool with `providers = ["api"]`. What guarantees the rule binds is
  the refusal of an `api/` job that matches no pool, and of one whose ledger
  path cannot be resolved (`~` with no HOME). It is also refused while the
  credit ledger (`--api-ledger`, default the ledger of `api_credit.py`) has a
  poison marker, because a poisoned ledger may count less than was spent; the
  `--pool` form of the credit pool checks it too. Any other model ignores the
  marker. Main's interim rule is that `api/` follows Max: it is taken only when
  Max refused and the credit pool is under its line, any Claude
  model. Admission enforces the line and the
  ledger, not the order: the order is by hand (a job asks for `api/MODEL`
  after Max refused) until the chains have an `api/` entry after `max/`
  (F755).
- A pool with `concurrency` and `providers` keys in `pools.toml` starts a
  job only while fewer jobs run on those providers than the limit. A job
  counts toward the limit only through the reservation it holds or
  carries (F1241). A job's provider is the part of its model before the
  slash. The limit is a
  count, a whole number at least 0 or inf for none; any other value
  refuses every job.
- A pool with a `routes` key (a list of entry prefixes such as `agy/gemini`,
  `agy/claude`, `agy/gpt`) also judges every entry that starts with one:
  agy serves two weekly meters under one provider, so a pool of the Gemini
  models and a pool of the Claude and GPT models are told apart by route.
- On a pool no entry of the chain file draws, screens run one at a time
  (Main 466): `check` reads the chain
  file each time (`--chains`, else as `model_chain.py`), and with
  `--running-from-proc`, `admission.screen_refusal` refuses a job there
  while a foreman of Knuth's screens (`--parent F158`) runs on it. A chain
  file it cannot read exempts nothing.

The count has two known gaps, both in row F531, which puts them in the
model: a foreman inside a lane sandbox sees only its own PID namespace, so
the limit can be overshot; and two foremen that start together can each
count the other and both be refused.

The tests are `//tools/agents:admission_test`. foreman.py calls it by
default (the freeze exception of
[foreman-py-freeze](../../docs/rules/process/foreman-py-freeze.md)).

## dashboard_lanes effort-report

```sh
python3 -I tools/agents/dashboard_lanes.py effort-report \
    --since TIME [--until TIME] [--decisions-log FILE] \
    [--pools-history FILE] [--sessions DIR] [--efforts FILE]
```

Three independent sections for F736, never combined into a computed share.
The inclusive window uses ISO times (`Z` or an offset; a missing offset means
UTC); `--until` defaults to now. This read-only operator command does not take
the dashboard write lock. Exit 0 produces a report, including explicit missing
sources; a bad or reversed time is exit 1, and bad arguments exit 2.

1. **Meter rise**, in points per pool, from `--pools-history` (default
   `~/.cache/dcfs-dashboard/pools_history.json`). Sum positive differences
   between consecutive in-window readings; a drop is a reset and adds nothing.
   No baseline or interpolation is invented at either edge. Zero or one reading
   is unmeasurable, not zero use, and so is a pool with an invalid history row
   whose time is unparsable or inside the window; an invalid row outside the
   window is only counted as skipped. Pools known from history or decisions are
   named even without in-window readings; unknown pools cannot be enumerated.
   The meter is the only truth about quota; overlapping pools are not summed.
2. **Admission decisions**, grouped by pool, owner and kind (`job`, `turn`,
   `review`), with admitted/refused counts and all tied commonest refusal
   reasons. `--decisions-log` defaults to
   `~/.cache/dcfs/admission_decisions.jsonl`, written by
   `admission.py:record_decision`, starting 2026-11-29 04:19 PST. A failed write
   is dropped silently, so counts are a lower bound. These are decisions, not
   starts or cost: a waiting entry re-judged appears once per judgment, so
   refusals per owner are judgments, not jobs. Admission charges nothing.
3. **Coordinators' draw**, in list-price dollars per coordinator, from
   `--sessions` (default `~/.cache/dcfs`), files
   `foreman-N.session.json.spend.jsonl`. `foreman_session.py:record_spend`
   records the CLI's costUSD summed over each turn's models, since 303f58f61
   (2026-11-29), only for drainer turns. Names use `tell.py:foremen` over
   `--efforts` (default `docs/plan/efforts/README.md` in the checkout). A
   missing file is unmeasurable, and so is a file with no valid turns or none
   in the window. Main, Brooks and the Concierge are unattributed:
   the old transcript code counted cache reads, not list-price dollars.

Every figure is labeled measured with its source; none is estimated because
there is no sound attribution rate. Dollars are not meter points and are never
converted at a fixed rate or subtracted. The unattributed meter use includes
workers, missing coordinator turns and possibly russ's own Max use, which the
meter cannot distinguish from ours. Torn or corrupt JSONL lines are skipped
and counted. Missing sources are explicit, never blank or silently zero.

`dashboard_lanes_effort_test.py:EffortTest` exercises these sections through
the subcommand (`//tools/agents:dashboard_lanes_effort_test`).
The merges-by-area half of F736 remains open.

## pool_draws

```sh
python3 -I tools/agents/pool_draws.py [--runs DIR] [--hours N]
```

Prints which step drew how many tokens from which pool, and when: one JSON
record per line, `{pool, run, step, start, end, tokens}` (and `coordinator`
when the run's `tokens.json` names one), for each pool a
foreman run in the last N hours (default 6) drew from. It reads the runs'
`tokens.json` (`~/.cache/dcfs/foreman-runs/*/`). `end` is the time
`tokens.json` was written; `start` is the time `usage.before` was written,
else `end` less the sessions' durations (an upper bound on the span: the
sessions may have run at once). `step` is the plan step the run's name starts
with, null for a run named otherwise. `tokens` is the ledger's count, cache
reads included, so compare it between runs of one pool, not between pools. A
free or local model draws no pool and is left out. The pool is judged as
`cost_data` judges it, from the backend foreman recorded in each session
(`foreman.session_backend`); a record with no backend, as in every file
written before foreman recorded one, counts as claude when it has a
`cost_usd` and as agy when it has none. A run still going has no
`tokens.json` and is not seen; a file that is unreadable or of another shape
is dropped whole with a note on stderr, as is a missing runs directory.

The tests are `//tools/agents:pool_draws_test`.

## review_verdict

Records the verdict of each review round by the git tree it decided on, so
that land and merge_lane can refuse a branch nobody reviewed (F443: twice a
foreman merged a "small fix" without the review that
[step-review](../../docs/rules/process/step-review.md) requires, and the rule
has no size exemption):

```
python3 -I tools/agents/review_verdict.py record --commit ID --model MODEL \
    --role ROLE --verdict VERDICT --round N [--reviewed ID] [--route ROUTE]
python3 -I tools/agents/review_verdict.py record --commit ID \
    --rebased-from ID [--main REV]
python3 -I tools/agents/review_verdict.py show --commit REV [--main REV]
python3 -I tools/agents/review_verdict.py next --commit TIP [--main REV]
python3 -I tools/agents/review_verdict.py note-run --run DIR --commit HEAD \
    --role ROLE --model MODEL [--main REV]
python3 -I tools/agents/review_verdict.py record-run --run DIR [--main REV]
python3 -I tools/agents/review_verdict.py send --label NAME [--repo LANE] \
    [--main REV] [--out DIR] [--answers FILE] [--wake-cmd CMD]
```

`send` also runs as
`bazel run //tools/agents:review_verdict -- send --repo LANE --label NAME`:
`bazel run` starts the tool in its runfiles, so `--repo` names the lane, and
the target declares model_chain.py and foreman.py, which `send` and its
seats run from beside review_verdict.py.

`record` writes `review/<tree>/<role>-<round>.json` in the dashboard
directory (`DCFS_DASHBOARD_DIR`, default `~/.cache/dcfs-dashboard`), beside
`premerge/<tree>.json` and keyed the same way (`premerge.record_path`): the
tree of `--commit`, as `git rev-parse ID^{tree}` gives it in the checkout
(`--repo`, default the current one). The record names the tree, the commit,
the commit the reviewer read (`reviewed`), the commit a rebase carried it
from (`rebased_from`, else null), the model, the role, the verdict, the
round, the date and, when `--route` gave it, the route the model was
reached by (`max`, `api`, `agy`; the trailer does not carry it). One file
per role and round, written whole or not at all (`premerge.write_json`: a
temporary file, `fsync`, `rename`): two reviewers of one tree never write
the same file. Recording a role's round
again with the same verdict replaces it; with another verdict it is
refused, as a round's verdict is never rewritten: a new verdict is a new
round. `show` prints what land would make of a commit (any ref) merged
into `--main` (default `origin/main`): the trailers, exit 0, or the
refusal, exit 1.

`next` is read-only: for the commits `--main`..`--commit` it prints one
line per review seat (`dcfs-reviewer`, `dcfs-style-reviewer`, and
`dcfs-fact-checker` once it has a record on the branch): `SEND ROLE`,
`HOLD ROLE: MERGE on COMMIT, waits for ROLES`, `DONE ROLE` or
`FIX ROLE: author fixes or answers first`, and, when every seat is DONE, a
last line `MAY MERGE`, or `NO MERGE: <why>` when land's check refuses the tip.
Whoever sends review rounds runs it before each round
([review-seat-scheduling](../../docs/rules/process/review-seat-scheduling.md)
says whom to send); `note-run` refuses a run of a seat listed as `HOLD`.

`send` sends that round, with no coordinator's session between a branch
and its seats (F1373). Run it in the author's lane, the branch checked out
and committed (`--repo`, default the current checkout). For each seat that
`next` lists as `SEND` for HEAD it asks `model_chain.py pick ROLE` for the
entry, writes the seat's brief, and starts the seat in a session of its own;
it prints `SEND ROLE: sent to ENTRY, run DIR` for each, and for the other
seats the line `next` prints. A MERGE of a model that may not decide a step
alone (`docs/rules/process/one-review-bar.md`) is followed by a review of
one that may: when that is the deciding seat's latest verdict (a NITS-FIXED
counts as the MERGE it reviewed, whatever model wrote it), and the seat
is `SEND`, or `DONE`, once every seat is `DONE`, with a bar that refuses
the tree (a seat that said MERGE is sent nothing before then,
`docs/rules/process/review-seat-scheduling.md`), `send` sends the seat
to `model_chain.py pick ROLE --only ENTRY ...`, the entries being those
`model_chain.py show` lists for the role, not as non-deciding, whose model
is Opus, holds a grant or holds `deciding` for every slice. A seat with no
model to run is
`SEND ROLE: not sent: ...` on stderr, and the exit status is 1. Seats have
no shell, so before starting them `send` writes what they read to
`.review/NAME/` of the lane: `tip/` (the tip's tree), `rules/` (main's
`AGENTS.md` and `docs/rules`: a branch is judged by the rules in force),
`branch.diff`, `commits.diff` (each commit's patch, oldest first), `log`,
`files`, `tree`, and `delta-ROLE.diff` for a seat whose latest verdict is on
a commit other than the tip (the diff since that commit). Each run's folder is
`NAME-ROLE` under `--out` (default `~/.cache/dcfs/foreman-runs`): `brief.md`,
`seat.log`, and what foreman.py leaves, `report.md` among them, which the
author reads; nothing merges the seats' reports. A label is one file name
(a letter or a digit, then letters, digits, dots, underscores and hyphens),
and is used once: a second `send` with it is refused, so a round is not
sent twice. A round of which no seat started (no model, or the seat's
process could not start) leaves no folder, and its label stays free. A lane
with uncommitted changes to tracked files is refused. So is a tip that cannot be
exported whole (git fails, or the tip holds a link that leaves its tree,
which Python's tarfile "data" filter refuses): nothing is sent and the
label stays free. A relative `--out` is the sender's, made absolute; under
`bazel run`, a relative `--repo`, `--out` or `--answers` is read in the
directory the caller ran Bazel from (`BUILD_WORKING_DIRECTORY`), not in the
tool's runfiles.
`--answers FILE` puts the file's text into every seat's brief, as the
author's answers to earlier findings (one it declines and why, an answer to
a seat's question) for the seat to check: no coordinator carries them.
With `--answers`, a seat listed as `FIX` is sent too, as
`FIX ROLE: answers sent to ENTRY, run DIR`: a round that reads the answers
on the same tree, which
[review-seat-scheduling](../../docs/rules/process/review-seat-scheduling.md)
allows. A file that cannot be read as UTF-8 text sends nothing.

A seat is `review_verdict.py seat`, which `send` starts and nobody types.
`send` gives it the id of the commit it exported (`--commit`), and a seat
whose lane is no longer at that commit starts no review. Otherwise it is
the three steps of the next paragraph in one process, `note-run`, then
`foreman.py --single --read-only --no-defer --detached-run --deciding-review`
with the flags `model_chain.py foreman-args ENTRY` prints, then
`record-run`, each only when the one before exited 0. A fact check is no
deciding review: its seat runs without `--deciding-review`, with the flags
of `foreman-args ENTRY --role dcfs-fact-checker`. `--no-defer`: a deferred
launch would be run again by a sweep with nobody left to record its
verdict, so a refused review ends the seat, and a `send` under a new label
sends it again. `--detached-run`: the seat is in a session of its own, and
foreman.py refuses a run without it when a foreman session's turn ran
`send`.
`--wake-cmd` is passed to foreman.py. Not sent by `send`, as `next` does
not list them: a rules review and a first fact check.

**A run records its own verdict.** The launcher of a deciding review runs
three commands in one task that runs in the background, and `foreman.py`
is unchanged (`docs/rules/process/foreman-py-freeze.md`). First
`review_verdict.py note-run --run DIR --commit HEAD --role ROLE --model M`
writes `review-run.json` into the run's directory (the commit and tree the
lane holds, the role, the model as the slice table names it). The note
is made with `--commit HEAD`: `record-run` compares the lane's HEAD tree
with the note's. `foreman.py` binds `DIR` read-write, so a reviewer can reach
the note: a read-only reviewer is kept off it only by
having no write tool (provenance of a record: row F877, F452). Then
`foreman.py` runs the review in the foreground into `DIR`, and only if
`note-run` exited 0: the launcher chains the three commands with `&&`, so a
refused `note-run` (a seat listed as `HOLD`) starts no review. When it exits
with status 0, `review_verdict.py record-run --run DIR` reads the verdict
from the last line of `report.md`, `VERDICT: MERGE|FIX|BLOCK`, and
records it as the next round of that role for the tree. The last line
alone decides: no other line of the report counts, whatever it says
(`**VERDICT: FIX**` above a last line `VERDICT: MERGE` records MERGE;
Main, 2026-11-13, F877: an "any dress" contract has no stopping point).
A report whose last line is not exactly that, a report that is not
UTF-8, a note that is missing, or a lane tree that moved since the note
records nothing and says why. A review brief
therefore asks for the verdict last only. When the record completes what
the tree needs (`judge`), `record-run` also prints
`tree T may merge: land BRANCH`: the launcher lands with no message from
anyone (Main, 2026-11-11). Nothing in the run is typed by a person or
copied by a model. `record` stays for rounds typed by hand and for passes
no launcher ran; `record-run` is the launcher's path, and no program
checked where a hand-typed verdict came from.

**Roles.** `--role` is one of the reviewer roles as `.claude/agents/` names
them: `dcfs-reviewer`, `dcfs-style-reviewer` and `dcfs-fact-checker`. A
tree merges only with a `dcfs-style-reviewer` verdict among its records:
step-review has every step's full diff reviewed by `dcfs-style-reviewer`
before it merges, and with a passing `dcfs-reviewer` round that meets
[one-review-bar](../../docs/rules/process/one-review-bar.md) (below; [one
quality bar](../../docs/rules/process/one-quality-bar.md)). The
orchestrator's own checks depend on what the step is, which no record says,
so the tool does not require them.

**Verdicts.** `MERGE`, `NITS-FIXED`, `FIX` and `BLOCK`. `NITS-FIXED` is a
round that said MERGE with nits, recorded on the commit with the nits fixed:
the `MERGE-AFTER-FIXES` of
[reviewed slices](/docs/rules/process/reviewed-slices.md), valid only for the
fixes the reviewer listed (the tool does not yet check that the diff since
the reviewed commit is confined to them, F526 (`docs/plan/followups/F526.tsv`));
`--reviewed` names the commit the reviewer read, which must be an ancestor
of it. Each role's highest round decides for that role. A tree merges when
every role's deciding verdict is `MERGE` or `NITS-FIXED`, the style
reviewer's among them; a `FIX` or `BLOCK` refuses until a later round of
that role on the same tree passes. A deciding `NITS-FIXED` passes only when
the commit it names is an ancestor of the commit judged and not on main,
and that commit's tree has a deciding `MERGE` of the same role: a `FIX`
whose findings were fixed is a new round on the new tree, never a
`NITS-FIXED`. These are checked when land and merge_lane judge, not only
when the record is written.

Mechanical carry (F738, slice 1; the design is
`docs/plan/notes/review-records-as-cached-actions-2026-11-07.md`). A record
written with `--main` also names `delta_id` and `base`: the hash of the
branch's own change (per file, its path, mode lines and the sorted +/- lines
of a zero-context `git diff`, no line number and no context) and the merge
base the reviewer read it on. A tree with no record of its own is judged by
the records that name the same delta on another base, when main's change
since that base is independent of the delta (`independence`): no file of the
delta is touched ("no shared file"), or a file is touched but no line of the
delta's hunks, nor within the three context lines ("disjoint hunks"), for
every path alike. A change of main within the context window, or a mode
change on either side, is a small delta read, not a carry. The carry also
needs the merge of main's change into the reviewed commit to be the branch's
tree (`git merge-tree`). A row edit of any file is part of the delta like any
other line: a changed row needs its neighbours alone. Not carried: a delta
that differs, a source that does not pass, a role whose last round on any tree
of the delta did not pass (the rounds of a role on a tree are ordered by their
round number, never by a date), a record that cannot be read as one, and a
record without a `delta_id` (those written before F738). `show` prints the row
the carry used, so a wrong row is visible, and judge's refusal ends with the
reasons the carries were refused. So far `judge` and `show` use this rule;
land's regate (the re-check land does itself) still carries by patch-id until
F738's slice 2 moves it onto the same rule.

A commit after the review makes a new tree, which has no record: the verdict is
void, as the pre-merge record is. A rebase onto a moved main makes a new tree
too, but one nobody needs to read again when it keeps the patch:
`record --commit NEW --rebased-from OLD` carries every record of OLD's tree to
NEW's, each marked `rebased_from: OLD`, when OLD's tree may merge and the change
of NEW over its merge base with `--main` is the change of OLD over its own, as
`git patch-id --verbatim` of the two diffs says (git-patch-id(1): the ID of a
patch, with line numbers ignored and no whitespace stripped, since indentation
is code in Python, YAML and Makefiles). A file the branch deletes is part of the
patch like any other. The follow-ups (F853) and the review findings (F854) are
one file per row or review, so what a branch adds is a new file, whose patch-id
no move of main changes. A patch-id git cannot give is no answer, and an empty
change has nothing to carry. A rebase that had to change the patch (a conflict
resolved, a line re-indented) is refused, and the new tree needs a review. Every
carried record is checked against NEW's records before any is written, so a
carry refused at one record (NEW holds its role and round with another verdict)
writes none. land and merge_lane check the patch and OLD's verdicts again when
they judge, in the lane, which keeps OLD after the rebase.

**Who records, and why a tool.** The foreman (or the orchestrator) that ran
the round, right after the reviewer's report, with the commit id the review
brief named. The deciding reviews are Claude subagents (`dcfs-reviewer`,
`dcfs-style-reviewer`) that the foreman's session dispatches; the C++
foreman's review rounds review a worker's job inside one run and never see
them, and `foreman.py` is frozen, so a small tool is the one place every
reviewer's verdict passes. What keeps a record from being wrong by accident:

- `--commit` is an id (7 to 64 hex digits), never a ref such as `HEAD`, which
  may have moved since the reviewer read the branch; it must be a commit of
  the checkout, and the tree is resolved from it, never typed;
- the verdict is one of the four, the round a number from 1, the role one of
  the three, the model a word a trailer can hold (no space, comma or
  parenthesis), and the trailer within 72 columns, which
  `.github/ci/commit_subjects.sh` holds a body line to;
- land and merge_lane read every file of the tree and refuse one they cannot
  read, whose fields disagree with its place (its tree, role or round), whose
  ids, date or verdict are malformed, whose `reviewed` is not its commit
  (or, for a `NITS-FIXED`, is), or whose trailer is over 72 columns: no
  answer, never a pass
  ([fail-no-answer](../../docs/rules/process/fail-no-answer.md)).

**One bar.** judge also holds the rule of
[one-review-bar](../../docs/rules/process/one-review-bar.md). Every tree needs a
`dcfs-reviewer` round, and it stands only when a MERGE of Opus (`claude-opus-5`
or later, with the route `max-`, `agy-` or `api-` and an effort suffix at
most), or of a
model that holds `deciding` for every slice (tests, errors, facts, evidence) in
`docs/plan/slice-screen.tsv` on main, or of a model russ granted the seat in
`docs/plan/deciding-grants.tsv` on main (`granted_models`, F942), stands for
the tree (`bar_problem`): on any path, protocol steps included. A grant's
columns are model (the records' form, route included:
`agy-gemini-4-carbon-high`), granted, words (russ's, starting
`russ, YYYY-MM-DD`) and ends; its one end, `slice-screen`, comes once
`slice-screen.tsv` on main holds any row for the model, so the screen's
report ends the grant with no other commit. A grants table with other
columns, a row of another width, a model named twice, another end or words
that do not start `russ, YYYY-MM-DD` is no answer. Only the MERGEs after the
role's last FIX or BLOCK count; a NITS-FIXED counts as the MERGE it reviewed,
not as its own model's review, and passes the NITS-FIXED check at every level
but for a carried one (`rebased_from`, F821). A table that cannot be read or
names a model and slice twice is no answer, and one is refused as stale, for
every model, when it has no `scorer` column or its rows were scored by another
`slice_score.py` or `review_findings.py` than main's (`scorer_digest`): after
either file changes on main, no screened model decides until
`slice_score --write` is rerun for it. The style and fact-check roles are
not deciding reviews and are not held.

Like the pre-merge record this is self-attestation, not proof: a record
written by hand for a review that never ran is deliberate, and out of scope.

**The gate.** land judges the verdicts in its step 2, against origin/main,
and merge_lane judges them again as one of its gates (`check_review`),
against main's commit that the tip fast-forwards, so that a direct
merge_lane run cannot skip the review. `review_verdict.py` is one of
merge_lane's gate sources (`gate_sources`, F218): a branch that edits it is
checked and merged by land from the gate checkout at origin/main. The
merge-gate models (`formal/mergegate*.tla`) model the red-main gate and the
evidence check; a merge the review gate refuses reaches neither and writes no
trace event, as one that is no fast-forward does.

**The trailers.** land writes, in step 2, one trailer per review round: for
each role its first round and its deciding one (one trailer when they are the
same round), ordered by round and then role, at the start of the body's
final trailer block, which holds its Co-Authored-By trailer
([commit-body](../../docs/rules/style/commit-body.md)):

```
Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)
Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)
Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)
Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
```

They are built from the records of the final tree only, never from text a
foreman types: land removes every `Reviewed-By` trailer of the tip's
trailer block (the key matched without regard to case, as
git-interpret-trailers(1) does) and adds the built ones, in order, at the
start of the block with
`git interpret-trailers --no-divider --if-exists add`, the first trailer
`--where start` and each next one `--where after` (just after the last
`Reviewed-By`), so the trailers that were there stay after them. The
trailer block is the message's last paragraph when every line of it is a
trailer or continues one, and it is not the subject: a
subject or a body paragraph that starts with `Reviewed-By:` is text, and
stays. When git places the trailers elsewhere than that block, step 2
refuses rather than write trailers it would not read back. A round on an
earlier tree (a FIX whose findings were then fixed) is void with that tree
and gives no trailer on the tip.

land merges fast-forward only (merge_lane), so there is no merge commit to
carry them; the tip is rewritten instead. land builds it with
`git commit-tree` from the tip's own tree and parents, its author (name, email
and date) and its committer's name and email, so it has the tree the verdicts
and the pre-merge record are keyed by and the parents that keep it a
fast-forward of main, and moves the branch with `git update-ref`, giving the
old tip as the expected value. `git commit-tree` runs no hook, and only the
message changes. A tip that already carries exactly the trailers is left
alone, so a second land run makes no new commit. When land strips a tip's
trailers ("land", above, says when; F1360), it rewrites the tip the same way.
The pre-merge record, the diff-coverage part and merge_lane read the tree and
the merge base, which the rewrite keeps; the commit id of the tip is the one
thing that changes, before the presubmit runs, and only the tip's: the
`.git-blame-ignore-revs` entries name commits below it.

A `Reviewed-By` on a commit below the tip (a tip land rewrote, with a
commit on top since) stands when a record of that commit's tree gives it;
any other is refused, naming the commit. A record of that tree that cannot be
read refuses too, naming the file: no answer, not a trailer to reword.

The tests are `//tools/agents:review_verdict_test`, for land's step 2
`//tools/agents:land_test`, and for the gate `ReviewGateTest` and
`GateSourceTest` in `//tools/agents:merge_lane_test`.

## lane_sandbox_launcher

Runs a command as one lane of the foremen, on the host's root filesystem,
read-only:

```
bazel run //tools/agents:lane_sandbox_launcher -- --lane=DIR [flags] -- COMMAND...
```

Problem P2 is only that foremen do not step on each other (russ/Main,
2026-10-31; `docs/plan/notes/lane-containment-model-2026-10-30.md`, whose
`formal/lane_containment.tla` has the declared binds). So a lane sees the host's
root (`--ro-bind / /`: `/usr`, `/bin`, `/etc`, the main checkout when it is
outside HOME) read-only, and writes only:

| Path | Mode | Flag, default |
|---|---|---|
| the lane's checkout | read-write | `--lane` (required) |
| the Bazel cache | read-write | `--bazel_cache`, `HOME/.cache/bazel` |
| the Bazel disk cache | read-write | `--disk_cache`, see below |
| the bazelisk download | read-only | `--bazelisk_cache`, see below |
| the gate slots | read-write | `--gate_slots`, see below |
| the credential files | read-only | `--credential_files`, none |
| explicit directories (e.g. main) | read-only | `--ro_dirs`, comma list, none |
| output, CLI sessions, dashboard | read-write | `--rw_dirs`, comma list, none |

The disk cache defaults to `HOME/.cache/bazel-disk-cache` and the bazelisk
download to `HOME/.cache/bazelisk`, each bound only if it exists. Gate slots
default to `/tmp/opencode/dcfs-bazel-slots` (`bazel_gate.py`, `LOCK_DIRECTORY`).

`--ro_dirs` binds directories at their own paths after HOME's tmpfs and before
the cache and lane binds, so a writable lane can sit inside a read-only main
checkout. No main checkout is inferred: the caller must list it. `--rw_dirs`
binds after the lane and credentials but before gate slots. Both lists require
clean absolute paths to existing directories, neither HOME nor above it
(including through symbolic links). Empty elements and duplicate directories,
within or across the two lists, are refused. So is an `--rw_dirs` directory that
holds an `--ro_dirs` one (its writable bind comes after and would cover it) or
lies in one outside the lane (it would be writable over the read-only bind;
deploy note, item 8: an `--out` in main or in another lane), but one in the
lane is allowed (`lane_sandbox_argv_test`,
`RefusesAWritableDirectoryInOrAboveAReadOnlyOne`). Bind sources are resolved
paths; destinations are the paths given.

`/tmp` is a tmpfs of the lane's own, so the gate slots directory is bound after
it; HOME is a tmpfs too (files below HOME are hidden unless explicitly bound),
with the binds above made into it. `/proc` is the lane's own PID namespace and
`/dev` a minimal one (`--devices` lists more). The network is the host's: P2 is
not network containment. `PATH` is `/usr/bin:/bin`.

**The launcher refuses to start a lane when the gate slots directory (the flag's
value, or the default) is not there**, exit 125 and the command not run. A lane
without it has a private `/tmp`, so its Bazel gate counts slots apart from the
host's and grants more than the host can run (F309); the launcher gives no
answer rather than a wrong one
([fail-no-answer](/docs/rules/process/fail-no-answer.md)). There is no
`--gate_slots=none`. A missing disk cache or download is no refusal: the first
is performance only and the second is read, not written. A directory named by
`--disk_cache` or `--bazelisk_cache` that is not there is refused, though: the
caller asked for it.

There is no lane image: the pinned lane rootfs, its extractor and the `--rootfs`
flag were removed in step S3 (they stay in history and in the `keep-*` refs).
The tests are `//tools/agents:lane_sandbox_argv_test` (the argv and its order),
`lane_sandbox_launcher_test` (the program, over a fake bubblewrap) and
`lane_sandbox_guest_test` (the real bubblewrap in a QEMU guest). The design is
`docs/plan/notes/lane-sandbox-2026-10-27.md`.

## lane_acceptance

The host-only acceptance check of the launcher, by hand, as the ordinary user
(`docs/plan/notes/lane-acceptance-2026-10-28.md`):

```
bazel run //tools/agents:lane_acceptance -- --record=PATH [--kvm] [--allow_dirty]
```

It runs the real launcher on the host's root and asks it, in a throwaway lane in
a scratch directory: `shell`, `git`, `python` and `tar` (run from the host's
`/usr`), `identity` (the user's ids, one id in the map, a file made in the lane
the user's, the host's root-owned bash shown as the overflow ids), `cgroup`
(read-only), `exit`, `status` (bubblewrap's stream), `kill` (SIGKILL of the
launcher ends every process below it), `bazel` (in a lane made a workspace,
with `MODULE.bazel` and the workspace's `.bazelversion`, `bazel --version` from
the host's `/usr/bin`, which is bazelisk, must print that version, with no
`USE_BAZEL_VERSION`; `not_present` when the host has
no bazel), `writes` (the
workspace's top level is unchanged) and, with `--kvm`, what opening `/dev/kvm`
gave. One line is appended to PATH with the commit, the digest of the inputs
(launcher, bubblewrap, this binary) and the result; `--stale` says whether the
digest changed. It is not a test and not in CI.

## quota_reading

One reading of the usage meters, printed together:

```
bazel run //tools/agents:quota_reading
python3 -I tools/agents/quota_reading.py   # no Bazel
```

It runs only the meters that a pool of the merged pools.toml names (the
`meter` of each pool of `$DCFS_POOLS`, else `~/.config/dcfs/pools.toml`,
whose `pool` list replaces the seed's whole;
`dashboard_lanes.configured_meters`, F1234). For each pool of
`dashboard_lanes.POOL_ORDER` whose meter runs it prints
`POOL: N% used, resets TIME` or `POOL: unreadable`; a pool of a meter no
pool names prints nothing. A pools file that cannot be read runs every
meter, with the reason on stderr. The meters: Claude's session and week
(`claude_usage.py`), agy's pools (`agy -p /usage`; process.md names `/usage`
the one to use, and `/quota` printed the same pools), the ChatGPT Plus
windows (`codex_meter.py --json`), the OpenCode Go windows
(`opencode_go.py`, text only: it has no --json flag) and the Cloudflare
Workers AI daily neurons (`cloudflare_meter.py`, one text line) and the
Ollama Pro month (`ollama_meter.py`, one text line). A meter
that fails, or a panel that lacks a pool, marks that pool unreadable; it never
guesses, never carries over an earlier reading and never reads a partial panel
as 0%. A Go window that has not started prints `not started` instead of a
reset. The reason is on stderr. Exit status 1 if any pool is unreadable, else
0. It writes no dashboard file: `dashboard_lanes.py quota` records readings,
of the same meters (and it drops a kept row of a meter no pool names),
with the same readers (`read_claude_meter`, `read_agy_meter`,
`read_codex_meter`, `read_go_meter`, `read_cloudflare_meter`,
`read_ollama_meter`) and the same
parsers. The partial-capture fix the plan queued for that command (a reading
that does not parse is skipped, never recorded as 0) is in
`parse_claude_usage`, tested by
`test_parse_claude_usage_partial_panel_has_no_week_row`. The tests are
`//tools/agents:quota_reading_test`.

## ollama_meter

Reads the Ollama Pro included allowance (a perishable monthly credit) with
`python3 -I tools/agents/ollama_meter.py`: `GET https://ollama.com/api/balance`
with the account's key as a bearer. The endpoint is not in Ollama's docs; it
was found by probing on 2026-11-04. The reply holds `included`
(`balance_usd`, `allowance_usd` and a `period` with `from` and `until`) and
`purchased` (`balance_usd`); percent used is the spent share of the
allowance and the reset is `period.until`. `GET /api/usage` (seven days of
request and token counts) is not read: the meter needs only the spent share
and the reset, and the balance gives both. The key is the one line of
`~/.config/opencode/ollama.key`, sent as a bearer and never printed (the test
fails if it appears in any output). It prints one
line with the label, the percent used and the reset (the spacing is
this module's own):

```
month  25.0% used  resets 2026-12-04T17:17:55Z
```

Any other shape, a balance outside 0 to the allowance or a reset that is not
a UTC time is an error, exit status 1. `dashboard_lanes.py quota` records the
row `Ollama Pro month` (`parse_ollama_usage`) and `quota_reading.py` prints
it. A pool shows it when `pools.toml` names it with `meter = "ollama"` and
`reading = "Ollama Pro month"`. The tests
are `//tools/agents:ollama_meter_test`, with a fake opener (no network).

## console_balance

Reads the Anthropic API credit balance from the Console's billing page
with
`bazel run //tools/agents:dashboard_lanes -- console-balance read`.
The Admin API is not available on an individual account (the legacy
reports answer 403 and the analytics API 404, Main, 2026-11-07), so the
balance is read the way the page reads it, with russ's own cookies (his
ruling, 2026-11-07: "Make a tool that I can put my cookies in to read it").
He installs them in
`~/.config/dcfs/anthropic-console.cookies`, mode 600 (a file others can read
is refused), as a Cookie header value or a Netscape `cookies.txt`; they are
read at each use and appear in no output, log or error. The endpoint is the
one the page requests: `GET /api/organizations/<org>/prepaid/credits` on
`platform.claude.com`, `<org>` being the `lastActiveOrg` cookie. The reply's
`promo_tranches` are the perishable credit (each with `granted_at` and
`expires_at`), apart from `amount_without_scoped_credits`, the purchased
balance, which is recorded and never spent toward. It prints:

```text
month  0.0% used  resets 2026-12-10T00:00:00Z
promotional $200.00 left of $200.00; purchased $15.37 (recorded, never spent toward); source Console prepaid/credits, read 2026-11-08T04:28:27Z
window 2026-11-07T01:46:14Z to 2026-12-10T00:00:00Z
```

The reset is the promotional credit's own `expires_at`, read from the
Console; nothing here assumes a renewal day or hour. An expired session (a
401 or 403, a redirect to the login page, an HTML reply) prints SESSION
EXPIRED and exits 2; any other failure exits 1. A reading is never carried
forward. `read --record [--ledger FILE]` also records the credit's window (the
tranche's `granted_at` to its `expires_at`) beside the API credit ledger, which
`api_credit.py`, `api_route.py` and `api_proxy.py` need: with no recorded
window, or a time outside it, they refuse and say the window is unknown, and
nothing assumes a renewal day or hour. It records the reading itself too
(`ledger.jsonl.reading`): the Console is the authority for what is left (russ,
2026-11-08), and the forwarder and the route admit against the latest reading
less what the ledger records since it (`api_credit.remaining_micro`), keeping
`api_credit.MARGIN_MICRO` back. The ledger only attributes spend to runs; the
per-run audit below checks that against the Console. The
tests are `//tools/agents:console_balance_test`, with a fake
opener (no network).

`dashboard_lanes.py quota` runs `read --record` and records the row
`Anthropic API credit` (`parse_console_balance`: exactly the three lines,
the window ending where the month line says), with `starts`, the tranche's
grant, as the row's window start; `quota_reading.py` prints it. A pool shows
it when `pools.toml` names it with `meter = "console_balance"` and
`reading = "Anthropic API credit"`; the dashboard then takes its window from
the reading, not from `window_days`. An expired session adds no row and
says SESSION EXPIRED on stderr; a row `quota.json` already holds stays, as
with every meter a pool names, and ages by the file's own reading time.
The kept rows of a meter no pool names are dropped (`quota_reading`,
above).

`console_balance.py audit` records its reading beside the ledger as
`read --record` does, and is the per-run check of the credit ledger
against the Console (`api_audit.py`). foreman runs it after every `api/` run,
once the forwarder has stopped: it reads the Console's balance and compares
its drop since the last audit with the ledger's settled cost over the same
interval. The Console's readings are whole cents, each off by under a cent,
so their difference is too; a gap of more than one cent between it and the
ledger is real: the ledger is poisoned (`api_credit.poison`, exit 3) and
foreman reports the run as failed with the gap, which is how the maintainer
hears of it. The first audit only records a baseline. A request still in
flight (an open reserve) lets any drop pass as spend to come, so such an audit
judges nothing (`busy`), not even a first reading. A run is counted as
unaudited when its route starts (`ApiRoute.start`), so a run that dies before
its audit stays counted (a foreman run whose reviews are on the credit too
counts once, at its first route); only an audit that returns `baseline`
or `ok` clears the count (`busy`, `short`, `stale`, an expired login,
exit 2, or an
unreadable page, exit 1, only warn). After three unaudited runs
`ApiRoute.refusal()` refuses to start another, naming the last verdict. A
`busy` is usually no pause since the last run (the ledger is quiet after
`api_credit.LAG_SETTLE_SECONDS`; audit by hand then); one that never clears
is an orphan reservation (a request whose proxy
died): settle it as `api_credit.py`'s text says, then run by hand
`bazel run //tools/agents:dashboard_lanes -- console-balance audit`: the
refusal stays until an audit returns `ok` or `baseline`. A reply charged at
its reserve because its usage was not seen is
marked `"bound": true` and counted at most, never at least. A run may
reserve and spend at most `api_credit.RUN_MAX_MICRO` (the proxy refuses
past it, "run limit"), and the ledger may hold at most
`api_credit.UNREAD_MAX_MICRO` since the last reading the Console confirmed
(refusal "unread limit"). A reading confirms only when the ledger has been
still for `api_credit.LAG_SETTLE_SECONDS` (no cost or reservation that
recent, none in flight, no orphan): the first assumption is that the Console
is current by then, and `LAG_SETTLE_SECONDS` (120) is at least twice the lag of
the one live sample, 9 s (2026-11-09; `LAG_SEEN_SECONDS`). The second
assumption is that the wall clock tracks real time: a forward step longer than
`LAG_SETTLE_SECONDS` less the Console's lag (a difference of at least half of
it, on the assumption, tested by one sample only, that the lag is at
most half) would confirm a reading too soon, and Main accepted it on the host's
NTP state (`timedatectl show`: NTP=yes, NTPSynchronized=yes, 2026-11-08; the
check against the Console reply's Date header is followups row F804). While
`api_credit.LAG_SETTLE_MEASURED` (2026-11-09: one sample, accepted by Main;
followups row F804 adds more) is
`None`, `api_credit.admissible` refuses every charged `api/` request ("api/ is
closed") unless the empty file `ledger.jsonl.measuring` exists, which is
made for a measurement run and removed after it (the refusal says
how; a marker over four hours old, dated in the future, a symlink or a hard
link no longer counts, and `LAG_SETTLE_MEASURED` must be a real
`YYYY-MM-DD` date). An audit inside the settle time is `busy`,
not judged and takes or moves no baseline (an over-drop still poisons).
A clock stepped back before the latest reading refuses every request
(503, naming the clock and the reading) until it passes the reading again,
and a cost settled meanwhile is dated at the reading.
Under continuous use no reading is quiet and
the unread limit refuses until one is: pause, then run
`bazel run //tools/agents:dashboard_lanes -- console-balance read --record`.
The margin is the limit's mispricing plus
two cents, $54 x 5% + $0.02 = $2.72, and `api_credit_model_test` checks the
contract against a Console that lags.
A bound row's unused slack expires after one later `ok`.
The state is `ledger.jsonl.audit`.

## stale_branches

Run `stale_branches.py --lane-dir DIR [--base origin/main] [--apply]` to check
one lane clone's local branches before anyone deletes them.
Each branch except the checked-out one, `main` and any `keep/` name is
`merged` (tip is an ancestor of the base), `applied` (the `git cherry`
output has no `+` line) or `unmerged`. Without `--apply` it prints `CLASS NAME`
lines and a count line and changes nothing. With `--apply` (the directory must
be named `lane-N`) it creates `refs/heads/keep/lane-N/NAME` at the tip,
verifies the ref resolves to the same commit, then runs `git branch -D` on the
merged and applied ones; unmerged ones are never touched, and a branch whose
keep ref already names another commit is left and exit status is 1. A
missing, non-git or dirty (tracked changes) clone, or a missing base, is one
stderr line and exit 1. Tested in `stale_branches_test.py` on real git
repositories.

## bazel_gate

The gate is always on: no environment variable, argument or other switch turns
it off (F214; `DCFS_BAZEL_GATE`, which did, is deleted, and
`NoSwitchTest` in `bazel_gate_test.py` runs a heavy command under many names of
a switch to show that each takes its units; the model's cell
`known_bugs/gate_disabled` is the record of what the switch was). A test that
runs the gate gives it a lock directory of its own, the `directory` argument of
`main` (a process: `python3 -I -c` over `bazel_gate.main(argv, directory)`), so
that it neither waits for the units of the host nor holds them
([rule](/docs/rules/process/parallelism-and-budget.md)).

Weighted admission for heavy Bazel clients, shared by every lane (F180,
step 25.179). Invoke it directly, not through `bazel run`:

```bash
python3 -I tools/agents/bazel_gate.py test --config=fast //tools/...
python3 -I tools/agents/bazel_gate.py bazel build //dcfs:dcfs
python3 -I tools/agents/bazel_gate.py bazelisk test //tools/agents/...
```

The wrapper forwards startup options,
program arguments after `run --`, exit status and signals. It writes the
pre-merge record when the command is `test --config=presubmit //...`, the one
command it supervises to record its result: see merge_lane, "The pre-merge
record". It refuses (exit 1, naming the file) to run a `bazel` that is a
wrapper of itself: the file that exec would find (`shutil.which` over `PATH`)
is a script, with a `#!` line, whose text names `bazel_gate`. A shim named
`bazel` first on `PATH` that runs the gate once made the gate's own
`os.execvp("bazel")` find the shim again, and two processes exec'd each other
for hours with no Bazel started (F277c). Name the real Bazel by path
(`python3 -I tools/agents/bazel_gate.py /usr/bin/bazel ...`) or put it first
on `PATH`.
`build`, `test`, `run` and `coverage` take units;
`query`, `cquery`, `aquery`, `info`, `shutdown` and `version` take none.
`help` and `license` are also unmetered, and so are the commands that run
no action and start no compile or test worker (read from `bazel help` and
`bazel help COMMAND` of Bazel 9.2.0): `clean` (with or without `--expunge`;
a `clean --expunge` once waited 39 minutes for two units, 2026-10-31),
`dump`, `canonicalize-flags`, `mod`, and `fetch` and `vendor`, which
download repositories as a query's loading does. `mobile-install` and
`print_action` build as `build` does and cost full weight like any
command not named here. Any unrecognized or missing
subcommand conservatively costs full weight and requires the wrapper in
bash_guard. Both use the same conservative command parser, not a copy of
Bazel's startup-option table. Use self-contained `--name=value` startup
options. Bare startup options other than `--batch`/`--nobatch` are ambiguous:
they cost a full slot, the guard refuses unwrapped invocations, and the
wrapper refuses execution with a diagnostic rather than guessing the
command boundary. Even a value spelled `query` cannot grant
free admission. See Bazel's [startup options](
https://bazel.build/reference/command-line-reference#startup-options).

**Budget:** the host has eight cores; lane `user.bazelrc` caps are four jobs,
four local CPUs and two local test jobs. Two four-CPU invocations fit. Split
each full slot into two two-CPU units: **four units total, two per full
invocation, one per light invocation**. Builds are light. Agent-tool tests
are host-only and light; other tools selections get one unconfigured query
over `tests(set(TARGETS))`, filtering test launcher `srcs` for `run-qemu.sh`
and formal test labels. It expands suites but traverses no dependency graph,
does no configured analysis and builds nothing. An error costs full weight.
The exact `--config=fast //tools/...` selection is also light, as specified
by F180 (`docs/plan/followups/F180.tsv`), and skips the query. This is a narrow
policy exception despite that wildcard's small QEMU tests; adding an explicit
guest target still costs full weight. No query is needed for obvious guest or
agent-tool selections. Relative,
external, target-pattern-file and unknown selections conservatively cost
full weight, as do `//dcfs`, `//test/qemu` and `//formal` test runs. Apart from
the explicit fast-tools exception, filters do not discount a selection.

Caps are appended after the caller's Bazel arguments (before `run --`):
light invocations get `--jobs=2 --local_resources=cpu=2`, full invocations
get four of each, and both get `--local_test_jobs=2`. Charging a light build
less without reducing its four compiler jobs would admit sixteen jobs on
eight cores. These are scheduler budgets, not OS CPU isolation; an arbitrary
`bazel run` program can itself start work outside Bazel's scheduler. The
wrapper does not rewrite Bazel invocations inside scripts or arbitrary
programs, and the hook is not a security boundary.

**A cap only lowers.** Bazel takes the last occurrence of a flag ("When
specified multiple times, the last instance wins", [user manual](
https://bazel.build/docs/user-manual), "Options"), so the gate
reads the caller's last `--jobs` (or `-j`), `--local_test_jobs` and
`--local_resources=cpu=` (as `--name=value` or `--name value`; a flag's
value, such as `--test_arg`'s, is not a flag) and appends the caller's own
value when it is a positive number below the cap, else the cap. A value the
gate cannot compare gets the cap: Bazel reads `auto`, `HOST_CPUS` and
`HOST_RAM` with an optional `[-|*]<float>` (the [command-line reference](
https://bazel.build/reference/command-line-reference), `--jobs`,
`--local_test_jobs`, `--local_resources`), and `0` for `--local_test_jobs`
leaves the test jobs to the local resources. Zero for the other two gets the
cap as well, as a conservative choice. Other resources of `--local_resources`
are not capped. A value that comes from a `--config` or an rc file is not
seen.

**Crash safety:** `/tmp/opencode/dcfs-bazel-slots/` is a fixed local shared
directory, independent of lane, HOME or TMPDIR. `admission` serializes
weighted acquisition, preventing partial-acquisition deadlock. A bounded
nonblocking scan takes the free `unit-0` through `unit-3` files; if that is
not enough, the caller **keeps what it took and keeps admission**, and waits
on every unit it found occupied at once (below, "The wait"): a thread per
unit blocks in `flock(LOCK_EX)` on a file description of its own. The unit of
each call that returns is the claim's, until it has its weight. The scan is
bounded by four files; there is no timer, sleep or poll/retry of work. A
partial claim held across the wait is safe because nobody else can hold one:
admission is held, so no other claim has started, and the holder of a unit
needs no admission to release it, since an admitted client only runs and
exits. The one holder that would need it is a gate that started a gate (below,
"A gate under a held claim"), which the gate refuses. A `bazel run`'s program
holds no unit (below), so a nested gate does not wait for its parent. A
signal during the wait raises `AdmissionCancelled` in the claim's own wait;
the descriptors close, and the units and admission go with them. SIGKILL or a
crash of the waiter is the same, the kernel removing the locks; its threads
die with it.

**Order.** The claims are served in the order of admission: a claim that does
not fit stays at the head of the line, and a claim that comes later (a light
one included) queues for admission behind it. Until 2026-10-31 a waiter let go
of admission and blocked on the lowest occupied unit; flock has no FIFO, so a
full-budget claim, which needs two units free at once, was overtaken for ever
by the one-unit claims that kept arriving and leaving. The incident: one full
presubmit and two lights held the four units, eight gates waited (two
presubmits, a TLC run, `//formal/...` and a `bazel clean --expunge` that
waited 39 minutes), and the host was at a load of 6.4 on 8 cores.
`formal/gate_stream.tla` models the stream: the gate before
(`BugAdmitWhileWaiting`) starves a full claim beside lights that begin again
(`known_bug_gate_full_starved_test`), and the gate now ends it
(`gate_full_not_starved_test`). Neither the model nor the code orders the
callers that wait for admission among themselves (flock(2) promises no order
to the callers blocked on one lock); the model assumes strong fairness for
admission: a gate that can take it again and again takes it.

**The queue in front of admission** (`gate_queue.py`, `gate_queue_test.py`;
2026-11-07). The wake-up order of admission left a land's full claim waiting
two hours on 2026-11-06 (19 gates competing, nothing landed for three). A claim
takes a ticket (a file in `queue/`, or `queue-land/` for the pre-merge
run, with an exclusive flock held while the claim lives) and calls for
admission only when no live ticket of its class is below its own; it waits on
the nearest live one with a blocking flock, and the kernel wakes it when that
owner ends (a ticket of a dead claim is a lock anyone can take, and is
removed). A land holds `lands-waiting` shared from its arrival until it is
admitted, and any other claim takes it exclusive, at the head of its queue,
before it calls for admission: it passes only while no land waits. So a land
waits for at most the claim that already called for admission. Lands go
ahead of every other claim (Main, 2026-11-06), so the others are not
starvation-free: while a land waits, the head of the others waits, and a land
that comes back each time keeps it waiting (the model's `Returning`). The
waits are not steps of `formal/gate.tla` (they stutter);
`formal/gate_order.tla` models them, with the two known bugs `unordered`
(any waiter passes) and `fifoOnly` (no land priority). The refinement of the
model by the code is checked by the tests, not by TLC.

**The wait.** The call that waits is the kernel's own: a blocked
`flock(LOCK_EX)` is woken when the lock is released, by the holder's exit or
by its death (the kernel removes the locks of a process when its last
descriptor closes, SIGKILL included, `flock(2)`), and returns with the lock
taken. No event is waited for, so no wake can be missed. An earlier version
of this change waited on an inotify watch of the slots directory
(`IN_CLOSE_WRITE`) so as to wake on the release of any unit; the kernel sends
the close event before it removes the lock (`__fput` calls `fsnotify_close`,
then `locks_remove_file`), so a waiter could read the event, find the unit
still held, and wait again for an event that did not come, while it held
admission and the host waited behind it (the review of 2026-10-31). The
blocking flock has no such gap. So a holder does not unlock its units before
it closes them, which that review asked for while the wait read close events:
no gate waits on a close event now (nor did any gate on main), and an unlock
would add a step to the trace and to `formal/gate.tla` that changes nothing a
waiter sees.
`test_a_close_before_the_unlock_does_not_wake_the_waiter` shows a close event
with the lock still held leaving the waiter blocked, and
`test_a_waiter_woken_by_a_close_event_fails` shows the tests reject that wait.

A blocked flock waits on one lock, so the claim (`_Waits` in
`bazel_gate.py`) waits on each unit it found occupied in a thread of its own,
each with an open file description of its own (`flock(2)`: descriptors from
separate `open` calls "are treated independently"), and the claim's own
thread waits on a `threading.Condition` until a thread has its lock, then
takes that file. A release of any unit it waits on wakes the call on that
unit, so no unit stands idle while the claim waits. The threads block every
signal, so that a signal reaches the claim's thread (`signal(7)`: "A
process-directed signal may be delivered to any one of the threads that does
not currently have the signal blocked"), where Python runs its handler and
the handler's `AdmissionCancelled` interrupts the wait (`threading`, "Lock
acquisition can now be interrupted by signals on POSIX").

A thread blocked in flock cannot be stopped from Python: the call is retried
after a signal unless the handler raised (PEP 475), and handlers run in the
main thread only; a close of its descriptor does not wake it (the flock system
call holds the file until it returns, `fs/locks.c`). So the waits that lose
are not stopped. A thread whose call returns once the claim waits no more (it
has its weight, or it ended by an exception) lets go of the lock at once
(`flock(LOCK_UN)`, then the close) and ends: it holds the unit for those two
calls, and nothing of the claim. The threads that lost are blocked until their
unit is released, or the gate's process ends, which ends them (daemon
threads); with them blocked, the gate runs its client as before. A gate's
threads never wait on a unit its claim holds (`WaitsApartFromClaim`).
`test_waiters_that_lost_let_go_of_the_units_they_get` shows each wait that
lost letting go of the unit it got. A wait that lost may wake while the gate
exits, where Python ends a thread that takes the GIL back once the
interpreter finalizes, so it touches nothing the exit needs: its file is
unbuffered, the trace's lines are `os.write`s, and nothing it raises leaves
the thread (an exception would be printed on `sys.stderr`, and a thread inside
a standard stream's buffer at the exit aborts the interpreter).
`test_a_lost_wait_that_wakes_while_the_gate_exits_changes_nothing` has such a
wait get its unit during the exit, with its unlock raising: the gate exits 0
and writes nothing on stderr.

**What the order costs.** While the head waits, nothing behind it is
admitted, and the units it has taken stand idle until it has its weight: a
light behind a full head that holds one unit waits until a second comes free,
though it could run on the first. No free unit stands idle: the head waits on
every unit it found occupied, and the first one released is its own
(`NoUnitIdleWhileClaimWaits`, `gate_wait_any_test`). From 2026-10-31 to
2026-11-01 the head blocked on the first unit it found occupied alone, and a
unit released meanwhile stood idle until that one call returned: a light head
that found `unit-0` held by a long presubmit and the others by short builds
kept the lights behind it waiting for the presubmit
(`known_bug_gate_wait_on_first_test`). The simulation of 2026-11-01
(`docs/plan/notes/gate-wait-any-2026-11-01/`: four units, a light claim takes
one and a full one two, Poisson arrivals, lognormal durations) put the mean
wait of a light claim at one claim per six minutes at 29 minutes for the gate
before 2026-10-31 (no order), 233 for the wait on the first unit and 27 for
the wait on any release, with a full claim's longest wait 588, 465 and 111
minutes. A sample of the host's slots every 30 s for an hour of that day's
work (`gate_sample.py.txt` there, which reads `/proc/locks`) found a gate
waiting in 56 of 107 samples, and fewer than four units held while one waited
in 11 of them: a unit stood free while a claim waited about one time in five,
under the wait on the first unit.

**A gate under a held claim.** While a gate holds units, the clients it runs
(the Bazel client, and the coverage step's clients of a pre-merge command) have
`DCFS_GATE_CLAIM=<pid>:<starttime>` in their environment: the gate's pid and
field 22 of `/proc/PID/stat` (the kernel's
`Documentation/filesystems/proc.rst`, `start_time`: the start in clock ticks
since boot, read from the last `)` of the line because the name of the process
may hold spaces and parentheses). A gate that starts with it set refuses at
once:
"bazel_gate: refusing to start: a gate started under a held claim would wait
for units its own parent holds", naming the pid, `fail-no-answer.md` and
`parallelism-and-budget.md`, exit 1, no weight read, no handler, no claim, a
`refused` trace line. Such a gate would wait for admission behind the claim at
the head of the line, which waits for the units its own parent holds, and its
parent's client waits for it: no one of them ends (formal/README.md,
`known_bug_gate_nested_under_claim_test`; with the refusal,
`gate_nested_refused_test`). Before this change it deadlocked only when units
ran short; since the head keeps admission it does so as soon as any other
claim is at the head, so it is refused. It refuses only a marker that names a
process that exists with that pid **and** that start time: a dead holder, or a
live process that has the number now (pid reuse), is no holder, so a marker
left in the environment of a long-lived Bazel server never refuses a later
gate. A marker that is not `<digits>:<digits>` is no holder either. A stale or
malformed marker is written on the `begin` line (`marker`). A run's program
runs after the claim is let go (F237d) and has no marker, so a gate it starts
claims as any other (`test_run_program_has_no_marker_and_its_nested_gate_claims`).
No gate is started under a claim today: the tools that run Bazel through the
gate (`test_first_tool`, `merge_lane --check`, `sweeps`, the CI scripts) do
it from a `bazel run` program or from the shell; the coverage step's check
(`//tools/diff_coverage:check`) runs only git. The refusal makes any that
does so loud instead of silent. Even a gate that would claim nothing (a
`query`) is refused: the marker does not read its weight.

*The limit of the refusal.* It is only as good as the marker's way to the
nested gate, through the environment and the process table, and two things
break either. A client that clears its environment before it starts the gate
(`env -i`, a wrapper that rebuilds the environment from nothing, a `sudo` or a
`bwrap` that resets it) takes `DCFS_GATE_CLAIM` away, and a gate in a pid
namespace of its own (a sandbox that hides the host's processes) cannot find
the holder's `/proc/PID`. In both the gate goes on, waits for admission behind
the claim at the head of the line and, if that claim waits for the units the
client's own gate holds, never ends, with no message, as it did before the
marker. That the refusal is blind there is recorded, not closed:
`test_a_client_that_clears_its_environment_is_not_refused` starts the gate
under an empty environment and shows it waiting. A client that has to clear its
environment must keep `DCFS_GATE_CLAIM` (the allow-list of `env -i` and of
`sudo`'s `env_keep`), or start Bazel from the program of a `bazel run`, which
holds no claim.

**Lanes still on an older gate.** Each lane runs the `bazel_gate.py` of its own
checkout, and the units and `admission` are shared by all of them. A lane on
the gate of before 2026-10-31 lets go of admission to wait, so it is no head of
the line: it can overtake a waiter of this gate, and while it waits for a unit
it takes the unit with a blocking flock and lets it go again (`LOCK_UN`), so
the unit it held is free at once and the line is as unfair as it was. A holder
of an older gate sets no marker, so a gate its client starts is not refused
either. The order and the refusal hold between gates of this version only: a
measurement of the wait before and after needs every lane rebased onto the
change (or its gate restarted), and one taken before is not a measurement of
it.

The gate remains the client's parent and owns the locks until the client
exits, except for the program of `bazel run` (below). Python's non-inheritable
`open` descriptors and
[`Popen(close_fds=True)`](https://docs.python.org/3/library/subprocess.html#subprocess.Popen)
keep locks out of the client and all servers or `bazel run` descendants.
Unlike inheritable descriptors plus exec, an idle daemon cannot extend a
claim. Forced `--batch` is no longer needed or inserted.
An explicitly requested `--batch` is still the caller's responsibility.
The gate waits for the client, not daemon descendants.

**`bazel run`:** the claim covers the build, not the program (F237d). The
gate adds `--script_path` to a `run` (one that names its own is left alone),
so the client builds under the claim and writes a script instead of running
the program; the gate lets go of the claim, then runs the script, which
`exec`s the program with the arguments after `--` and the gate's stdin. A
program that runs Bazel through the gate again (`merge_lane --check` and
`tools/test_first_tool`, below) is then a nested gate that
claims while its parent holds nothing; a claim held through the program
deadlocked two such parents (`formal/README.md`, "The gate model":
`gate_hold_through_program`; `gate_nested_test`). This is what `bazel help run` advises: "If your script
needs stdin or execution not constrained by the bazel lock, use 'bazel run
--script_path' to write a script and then execute it." The program's work
is therefore not charged against the budget, which was already so for what
it starts outside Bazel's scheduler (above). A failed build runs no program
and returns the client's status. A signal in the program's phase is
forwarded to the program as it is to the client. The program is the build's
next client, so F311's rule holds for it (below): `child` is reset and
`launching` set before the claim is let go, so a signal that comes from
there until the program is bound waits in `pending` and is sent to it, as for
a client that starts; one that comes in the few instructions between the
build's `child.wait()` returning and that reset is lost, as after any client
(below), and the program runs; one after the program's `wait` returned is
swallowed and the gate returns the program's status
(`test_signal_while_the_program_starts_is_queued_for_it`,
`test_signal_before_the_claim_of_a_run_is_let_go_is_queued_for_it`,
`test_signal_after_a_wait_of_a_run_is_lost_and_status_is_the_programs`).

The pre-merge command is a `test`, so it has no script and no program. The
`bazel run //tools/diff_coverage:check` of its coverage step is not run this
way either: `spawn` starts it as a client under the pre-merge claim, with no
`--script_path`, because the step reads its output and the check starts no
Bazel (a signal reaches it, as it reaches the other coverage clients:
`test_the_checks_run_is_a_client_of_the_claim_not_a_script`,
`test_a_signal_while_the_checks_run_client_runs_reaches_it`). The same check
run by a person through the gate is a `bazel run` like any other.

**Every Bazel client goes through the gate.** Since the claim of a run does
not cover its program, a program's own Bazel calls are charged only if they
go through the gate again, as a nested gate under a run that holds nothing
(`formal/README.md`, "The gate model": `gate_nested_gated_test`). The clients
of the repository that did not are routed: `tools/test_first_tool` runs
`python3 -I GATE bazel test ...` with the `--bazel_gate` that `bazel run`
passes (this directory's `bazel_gate.py` and `premerge.py`, as data of the
tool: the gate of the checkout the tool was built in, which is main's own in
the F218 gate checkout); `.github/ci/test.sh`, `coverage.sh`, `noisy.sh`,
`osv.sh` and `profile.sh`, the steps of `.github/workflows/ci.yml` and
`mutation.yml`, `tools/reproducible_build.sh` and `tools/style_check.py` run
`python3 -I tools/agents/bazel_gate.py bazel ...`; `sweeps.py` does the same
for its `info` and `shutdown` (unmetered, whatever workspace the server
serves), and `tools/mutation/mutate.py` runs its `--bazel` program through its
`--gate` (the real workspace's, not the scratch copy's, which a mutant may
change). `foreman.py` and the C++ foreman run the history check's
`bazel run //tools:test_first_tool` in the F218 gate checkout through the gate
that checkout holds
(`python3 -I tools/agents/bazel_gate.py`, relative to it: main's copy, like
the other checkers). On a CI runner the gate is on too: a command that takes
units makes `/tmp/opencode/dcfs-bazel-slots` on demand (`_claim`; `query`,
`cquery` and `shutdown` take none and make nothing), nothing needs `/dev/kvm`,
and the only requirement is `python3`, one of `prepare.sh`'s
`HOST_PACKAGES`. `test.sh` runs its `query`, `cquery` and
`test` in turn through one gate each, holding no claim between them (the
model's `gate_wrapper_test`).
`tools/repo_shape.py` checks it (`bazel_through_the_gate`,
[the rule](/docs/rules/process/parallelism-and-budget.md)): a script or tool
of `tools/`, `.github/`, `test/` or `bench/` that runs `bazel` or `bazelisk`
at the command position of a shell or workflow line, or as the first element
of a Python or C++ argv, other than through the gate, is reported with its
file and line, unless `tools/repo_shape_bazel_clients.txt` lists the file
with a reason. A test file is not read, nor a program held in a variable
whose name has no `bazel` in it, a multi-line list whose first line ends at
the opening bracket, or a command built from a string. The list only shrinks.
It names the gate itself and the Bash hook (which rewrites a parsed command
line and runs nothing): nothing else.

SIGINT, SIGTERM, SIGHUP and SIGQUIT sent to the gate are forwarded to the
client; terminal process-group signals also reach the client directly.
Consequently Ctrl-C can deliver SIGINT twice, directly and via forwarding;
the gate does not distinguish terminal-group signals from targeted signals.
The gate retains locks while waiting for client exit, returns normal exit
codes unchanged and maps signal termination to `128 + signal`, following
[Bash's exit-status convention](
https://www.gnu.org/software/bash/manual/html_node/Exit-Status.html).
Handlers are installed before admission. A signal during an admission or
unit wait cancels that wait and returns `128 + signal` without starting a
client or printing a traceback; closing the lock descriptors releases any
partial claim, as `flock(2)` releases a lock on the last close. Once
spawning begins, signals are queued until spawn ends and then forwarded.
Handlers are restored after execution; an unknown native handler (`None` in
Python) restores to `SIG_DFL`, as Python cannot reinstall that unknown
handler. A signal that arrives after the last client's `child.wait()`
returns (a run's program: its `wait`) and before the handlers are restored is
forwarded to a client that has already exited, and
[`Popen.send_signal`](
https://docs.python.org/3/library/subprocess.html#subprocess.Popen.send_signal)
does nothing for a process that has completed: the signal is swallowed, and
the gate returns the client's own status, not `128 + signal`. The window
covers the release of the claim, which happens in the middle of it (a run's
claim is let go before its program, so for a run the window of the build's
client is the few instructions before the program is awaited). The
model checks that a signal is lost only then
(`NoSignalLostWhileClientRuns`, `formal/README.md`, "The gate model"), and
`test_signal_after_wait_returns_is_lost_and_status_is_the_clients` pins it. A
run can have a client after the first: the pre-merge command runs the presubmit
run, then the coverage step's `bazel build`, `info`, `coverage` and `run` of the
check, one after the other under the one claim. While the first has exited with
status 0 and its record is written, the gate cannot know which client is the
last, so from the exit of the first until the coverage step returns a signal
that comes while no client runs cancels the gate as one before the first client
does: it returns `128 + signal`, and no further client starts (the model's
`NoSignalDroppedBeforeNextClient`, `formal/gate.tla`; `GateCoverageTest` in
`premerge_test.py` pins it). Each write of the record is whole or not at all
(`premerge.write_record`); a cancel between the two writes of the presubmit
record, or after a coverage part was begun, leaves one without its marker, which
`merge_lane` refuses, as for a killed run. A signal while one of those clients
starts waits in `pending` and goes to it, as for the first. The trace spec of
the committed model (`GateTrace.tla`) does not explain a signal in this part of
a run (`cancel`, `queued` or `forwarded` after the presubmit client's `reaped`
line, whose coverage clients write no lines of their own):
`//formal:trace_gate_test` does not run the path. The model has the property
(`formal/README.md`, "The gate model"). The paragraph above is the case of every
other run: a run that is not pre-merge, one whose first client failed or wrote
no record, and the signal after the coverage step returned. These guarantees
start at admission, after any preliminary classification query. Forwarding is to
the client (a run's program, once it runs), relying on Bazel to manage its own
run children, not to a new session that would change terminal/job-control
behaviour.

**SIGKILL tradeoff:** killing the gate closes its locks immediately but can
leave its client and run children executing unclaimed. This is accepted;
do not use SIGKILL as normal cancellation. Linux `PR_SET_PDEATHSIG` could
kill the immediate client, but adds a pre-exec parent-death race and does not
cover all run descendants or idle servers. It cannot make whole-tree exit
and lock release atomic. No claim survives merely because a daemon does.
Spawn failure and normal client exit also release all locks.
**Never unlink or replace lock
files or clean this directory while invocations may exist.** Empty files
are not stale reservations and need no cleanup.

Prior art: Linux [flock(2)](https://man7.org/linux/man-pages/man2/flock.2.html)
and Python [fcntl.flock](https://docs.python.org/3/library/fcntl.html#fcntl.flock),
read before implementation; unlike a PID ledger or process-shared counter,
the kernel owns cleanup after SIGKILL. The repository already uses flock
for meter readers. A service or System V semaphore would add lifecycle or
undo bookkeeping this file-descriptor primitive does not need. Query syntax
is from the [Bazel query language](https://bazel.build/query/language#attr).
Tests: `//tools/agents:bazel_gate_test`, with real locks, separate processes,
pipe rendezvous and daemon/SIGKILL coverage; no timing-based assertions.
`WaiterMutantsTest` runs the tests of the wait against copies of the gate with
a waiter that misses a release (a wait on a descriptor that gets no release),
one that lets go of the unit it woke for, and one that lets go of admission,
and requires each to fail the test written for it, with the unchanged gate
passing the same tests.
The gate is modelled in `formal/gate.tla` (no unit leaked or held twice, no
waiter holding admission, no deadlock, a claim released when its gate dies),
and `//formal:trace_gate_test` runs these tests with the gate's trace on
(`DCFS_BAZEL_GATE_TRACE`, a file the gate appends one JSON line per step to)
and checks each test's trace against the model: `formal/README.md`, "The gate
model" and "Trace validation of the gate".

PSI admission and splitting the machine-load/quota rule remain F180 follow-up
work, not part of this wrapper.

## bash_guard

The hook also returns the matching section of
`docs/rules/checklist-orchestrator.md` as nonblocking context: foreman
dispatches and `opencode run --session` messages select `before-dispatch`,
merge_lane selects `before-merge`, and kill/pkill selects `before-stop`.
This uses stdout JSON with `hookSpecificOutput.hookEventName: PreToolUse`
and `additionalContext`, without a permission decision, per Claude Code's
[PreToolUse decision control](https://code.claude.com/docs/en/hooks#pretooluse-decision-control)
(read 2026-10-25). Existing refusals still exit 2; reminders never grant
permission or introduce a refusal. Unrelated commands remain silent.
The checklist parser does not inspect shell strings, substitutions or
here-documents.

A PreToolUse hook on Bash and Monitor (step 25.67, with 25.45 item 6;
Monitor runs a shell command too, so the matcher names both) that refuses the
commands the process rules forbid, before they run. Claude Code passes the
tool call as JSON on stdin (`tool_name`, `tool_input.command`, `cwd`, which
follows the shell's `cd`, and `agent_id` inside a subagent); a refusal is exit
code 2 with the reasons on stderr, which Claude Code shows the agent; anything
else exits 0, except a malformed input or a failure of the guard itself,
which exit 2 (F813, below). Each message names the rule's anchor and gives
the one-line fix.

| Refused | Rule |
|---|---|
| heavy `bazel` or `bazelisk` invocation without `python3 -I tools/agents/bazel_gate.py` | F180, [`rule-parallelism-and-budget`](/docs/rules/process/parallelism-and-budget.md) |
| `pkill -f` / `pgrep -f` whose pattern matches the command text (the shell's own command line) | [`rule-no-pkill-self`](/docs/rules/agents/no-pkill-self.md) |
| a `bazel` command in the main checkout, run by a lane agent (a session whose project directory is a lane, or any subagent) | [`rule-cd-into-lane`](/docs/rules/agents/cd-into-lane.md) |
| `bazel run` with `--config=fast` before `--` | [`rule-no-bazel-run-fast`](/docs/rules/process/no-bazel-run-fast.md) |
| `git reset --hard` where `git status` shows changes to tracked files, unless an earlier `git commit`, `stash` or the like in the command may clean the tree | [`rule-no-reset-hard-dirty`](/docs/rules/process/no-reset-hard-dirty.md) |
| `bazel ... \| tail`, `\| head` or `\| grep` when an `&&` follows it, unless `set -o pipefail` came first | [`rule-no-pipe-bazel`](/docs/rules/process/no-pipe-bazel.md) |
| a test run outside Bazel: `python3 x_test.py` (any python, options, `time`/`nohup`/`env`, pipelines, `sh -c` scripts), `bash x_test.sh`, `./x_test.py`, a test binary (`./bazel-bin/.../x_test`), `pytest`, `python3 -m unittest`/`-m pytest`/`-m ..._test`; not reading, editing or committing a test file, `bazel`, or a script not named `*_test` | [`rule-no-direct-test-run`](/docs/rules/process/no-direct-test-run.md) |
| `kill`, `pkill` or `killall` of a process that is not yours: its working directory is not under your lane (or its `.gate` tree) and it was not started by your agent (the nearest agent CLI above the hook, or a descendant of it); the refusal names the owner's lane. `kill $VAR`, process groups and `pkill` selectors other than a name (`-u`, `-P`, `-t` ...) cannot be checked and are refused; so is a `/proc` entry that cannot be read. An orphan (its owner provably gone: session leader dead or reparented to init or a subreaper, no live agent above it, in its session or with its lane as directory, same user) may be killed, and the hook says which case applied | [`rule-kill-only-your-own`](/docs/rules/process/kill-only-your-own.md) |

It parses with `shlex` and allows what it cannot parse (an unbalanced quote, a
here-document, a `cd` into a variable, an invalid regex; a `kill`, `pkill` or
`killall` with a pattern it cannot read is refused instead). It looks inside
the script of `sh -c`/`bash -c`/`zsh -c`/`dash -c` and `eval` for
`rule-no-direct-test-run` and `rule-kill-only-your-own`, not inside
`python -c` code or here-documents.
A hook input it cannot read (not JSON, nested or large beyond what it can
hold, not an object), one with no `tool_name` string (the hook is registered
for Bash and Monitor only, so the key was renamed), a Bash or Monitor call
with no command string (a Monitor WebSocket watch, which has `ws` instead of
`command`, runs no shell and is allowed), or an exception of its own, is
refused with a message naming the cause (F813): the harness's contract
changed or the guard broke, and an allow would leave every rule off
silently. A failed import of `bazel_gate` or of a module it imports
(`gate_queue`, `premerge`; an exception or a `SystemExit` at import, as a
dirty main checkout can cause since the hook runs its copy) is caught: every
rule that needs no import stays in force, an unwrapped Bazel command is
refused naming the failure (the stand-in has no free command, so
`bazel shutdown` too), and a wrapped one is judged by the other rules only,
since `bazel_gate.py` cannot start when its imports fail (F1132). What the
program cannot report itself (a failed import of `bash_guard.py` itself,
`python3` not starting, the timeout) is blocked by `"onFailure": "block"` in
the hook entry (Claude Code 2.1.295 and later, as for `agent_guard`; the
hooks reference, "Block the action when a hook fails"). Polling loops and
Docker without `sg docker` are not
refused (russ, 2026-10-20). Registered in the checked-in
`.claude/settings.json`, which runs the main checkout's copy from every lane
(`${CLAUDE_PROJECT_DIR%%/lanes/*}`; russ, 2026-11-19: "Go ahead and make the
change yourself"). So a lane's edit to `bash_guard.py` takes effect only after
it lands, and a broken `bash_guard.py` on main refuses the guarded calls in
every lane:

Wrapped Bazel commands still get the existing lane, run-fast and pipeline
checks. Mentioning the wrapper in an `echo` does not authorize another
command; query-only invocations do not require the wrapper.

```json
{"hooks": {"PreToolUse": [{"matcher": "Bash|Monitor", "hooks": [{"type": "command", "command": "python3 -I \"${CLAUDE_PROJECT_DIR%%/lanes/*}\"/tools/agents/bash_guard.py", "timeout": 10, "onFailure": "block"}]}]}}
```

Tests: `//tools/agents:bash_guard_test`.

## agent_guard

A PreToolUse hook on `Agent` that makes a subagent started through Claude Code's
Agent tool (one of a foreman's review agents, for one) pass admission before it
draws the Claude pools; foreman.py was the only caller of admission, so these
ran on Max unjudged. Claude Code passes the call as JSON on stdin; the hook runs
`admission.py check --model claude --priority P`, as foreman.py does, and a
refusal is exit code 2 with admission's reason on stderr, which Claude Code
shows the agent in place of the subagent, as bash_guard does
([PreToolUse](https://code.claude.com/docs/en/hooks#pretooluse-decision-control),
read 2026-10-25).

Every Agent-tool subagent is a Claude one, so the model is always `claude`
whatever `tool_input.model` says: the Claude pools tell apart only the
provider. A subagent whose `tool_input.subagent_type` is `dcfs-reviewer` or
`dcfs-style-reviewer` is taken to be a deciding review (priority 1,
`--deciding`: no burn-rate refusal, but the ceiling holds, and no reading is
no answer); any other is priority 3. The priority comes from that name alone.
Admission that cannot answer (it fails, cannot be imported, or does not say
`admitted: claude`) refuses, and so does a hook input that is not a JSON
object with a `tool_input` object: a blocked Agent call is easy to recover
from.

Known gaps:

- The hook fails closed (Main, 2026-11-07): a crash of the script, an exit other
  than 0 or 2 or a run past the 10 s `timeout` blocks the call, because the hook
  sets `"onFailure": "block"` (Claude Code 2.1.295 and later; Claude Code hooks
  reference, "Block the action when a hook fails"). Without it only exit code 2
  blocks. Admission reads local files and answers at once, so the timeout is
  short (10 s; the hooks' default is 600 s): a stalled admission is a failure. A
  broken admission configuration (an unreadable `DCFS_POOLS` or pools file), a
  missing script and an unset `CLAUDE_PROJECT_DIR` (Python cannot open the
  script: exit 2) therefore refuse every subagent, in every clone, until fixed;
  a missing default pools file is not broken; the seed stands. A failure of the
  hook to answer says "admission gave no answer (CAUSE); the hook is failing
  closed", which a scan of the refusals can count; admission's own refusal (a
  pool over budget) passes through with its own reason.
- Only the Agent tool is gated. A subagent resumed with `SendMessage`, a
  Workflow's agents and an agent team's teammates are not.
- The hook runs the main checkout's `agent_guard.py` from every lane
  (`${CLAUDE_PROJECT_DIR%%/lanes/*}` in `.claude/settings.json`; russ,
  2026-11-19), so a lane's edit to it takes effect only after it lands, and a
  broken `agent_guard.py` or admission on main refuses every subagent in every
  lane.
- Subagents launched in parallel each see the same reading, so they are
  admitted together; the reading catches up at the next refresh.
- The hook does not count a subagent's own spend.

```json
{"hooks": {"PreToolUse": [{"matcher": "Agent", "hooks": [{"type": "command", "command": "python3 -I \"${CLAUDE_PROJECT_DIR%%/lanes/*}\"/tools/agents/agent_guard.py", "timeout": 10, "onFailure": "block"}]}]}}
```

Tests: `//tools/agents:agent_guard_test`.

## dashboard

Mission Control, the second dashboard (step 25.94). It replaces the claude.ai
artifact for the OpenCode setup, which has no hooks to upload from. It
collects the **Ops** and **Product** views into one state file and prints
them as text; the page shows the **Ops** view. `dashboard_lanes.py` keeps
the lanes table and dashboard files; `dashboard.py` imports its meter
parsers, `lane_branch` and file helpers.

```bash
python3 -I tools/agents/dashboard.py refresh [--read-meters]
python3 -I tools/agents/dashboard.py show
```

- `refresh` collects every section, writes `state.json` and `index.html` in
  the dashboard directory (`$DCFS_DASHBOARD_DIR`, default
  `~/.cache/dcfs-dashboard/`) under the same lock as `dashboard_lanes.py`, and
  prints one line on stderr per
  problem. It exits 0 with a partial state. A collector that fails keeps the
  previous value of its section, names it in `stale` and adds one line to
  `errors`; nothing is retried. It reads files, `/proc` and a few commands
  (`git`, `opencode api get /api/session`) once. It starts no process that
  outlives it; the one command it may wait for is the orchestrator wake of
  "Open follow-ups" below.
- `refresh --read-meters` also runs `claude_usage.py` (90 s deadline) and
  `agy -p /usage` (120 s) in the foreground. Without it the pools use the
  newest reading already on disk: the panels foreman records around each run
  (`usage.before`, `usage.after`), `quota.json` and, for the Claude pools,
  the `rate_limit` readings in foreman's `tokens.json` (below), by the
  file's modification time (a `rate_limit`, and a `quota.json` row that has
  one, such as the Claude week's, by its own `read_at`), shown as "read N
  min ago".
- `show` prints the state: no collecting, so it is instant and works on a
  state another session wrote.
- `foreman.py` runs `dashboard.py refresh` once when each run ends (flag
  `--dashboard-cmd`); a failing refresh is reported on stderr and never
  changes the run's exit code. The orchestrator and russ run it by hand too.

**The page**, `~/.cache/dcfs-dashboard/index.html`, is one self-contained
file made with `string.Template`: inline CSS, no network fetch, no
`<meta refresh>`, no timer. Bookmark it as a `file://` URL and reload it. It
is the **Ops** view. Each pool is a chip (a shape and the status in words:
on track, under, over, cannot finish, exhausted, paused, ...) over a bar: the
coloured part is what is used, the black tick is how much of the window's
time has gone, so a bar ahead of its tick is running fast. The page's one
script rewrites each "read N min ago" once, when the page loads, so an old
page does not claim to be fresh. The panels added by 25.94b name their source
files under their titles.

**Ops**: open follow-ups, pools on track, quota burn rate, waiting on russ,
liveness, merged and CI.

- **Open follow-ups** is the first Ops panel: the open rows of
  `docs/plan/followups/` (`followups.is_open`: the status word is empty
  or `open`), grouped by owner (the orchestrator first, then the owners
  sorted, rows in number order), each with its id, age in days since its
  date, trigger, the first 100 characters of its text (an ellipsis when
  cut) and a state: `fired` (its trigger has fired), `in flight` (a running
  foreman run's step or `--parent` names the row's step or id, which wins
  over `fired`) or `waiting`. A row fired for more than a day, counted from
  the day its trigger fired (for a `date:` trigger the later of its own day
  and the row's date; for a `merged:` trigger the day its step landed on
  main; for a `closed:` trigger the row's date, the file recording no
  closure moment), that no running run names is flagged
  `fired, not dispatched` and sorts first in its group. When the foremen
  collector failed, the flag is withheld: the running list is the last good
  scan, so the panel cannot know that no run is dispatching the row. Every
  other row (a status word like `done`, `closed`, `standing` or
  `superseded`) is counted once under the table, not listed. A refresh
  that cannot read or parse the rows keeps the last good section, marks it
  stale and adds one `followups:` error naming the files. The refresh also
  wakes the orchestrator for the fired rows it owns, once per row: see
  `followups`.
- **Claude pools** (`Claude week`, `Claude session`) take the newest of the
  panel readings above and the `rate_limit` of every claude session foreman
  has run: its `seven_day` window is the week and its `five_hour` window the
  session. Claude Code states these figures itself in the stream, so a
  `rate_limit` newer than the panel wins and the panel (`claude_usage.py`,
  scraped from a pty) is the fallback; the row's `source` says which. A
  `rate_limit` utilization is a fraction of the window, shown as a percent
  with one decimal, and its reset is epoch seconds.
- **Pools** start with `config/pools.toml`, overlaid by
  `~/.config/dcfs/pools.toml` (or `$DCFS_POOLS`); the
  repository names no account. `testdata/pools.example.toml` documents the
  keys. A `weekly` or `monthly` pool is judged by pace: `under` (it will end
  more than 10 points short of its target, 95 by default), `over` (it will
  run dry before the reset, with when), `on track`, `cannot finish` (a plan
  with `cap_week` and `cap_5h` cannot spend the rest in the time left),
  `exhausted`, `reset passed` (the reading predates the reset) or
  `no window`. The config's top-level `opencode`, `claude`, `agy`, `git` and
  `python3` keys give the path of each program the dashboard runs; one not
  given is looked up on PATH. A systemd user service or timer gets the user
  instance's environment, built from the `environment.d` files
  (environment.d(5)), not from a login shell's profile: on russ's machine its
  PATH (`systemctl --user show-environment`, 2026-10-23) lacks
  `~/.npm-packages/bin`, and his timer failed every `opencode` call with "No
  such file or directory". So a program installed outside that PATH needs its
  path here. A program that is not
  found is one `tools:` error naming what it was looked up as and the fix,
  however many sections ran it, and those sections are stale.
  `claude_usage.py` takes the `claude` path as `--claude`.
  The pace is the slope of the pool's own readings over the last
  day (`pools_history.json`), else its mean over the window. A weekly reading
  lower than an earlier one in its window is refused as a misread meter and
  the last good one stands. `session` pools (five-hour windows) are
  `available` or `exhausted`; a `daily` pool no meter reads (a free tier) is
  `spent` while its mark in `~/.cache/dcfs/model_availability.json` stands,
  else `unused`, and one a meter reads (`meter = "cloudflare"`, the Workers
  AI day of `cloudflare_meter.py`) is judged by its window, as a weekly one
  is, over one day, or shows `no reading` when nothing read it.
  `quota_gaps` names three gaps: a `quota.json` row no pool is judged by, a
  pool of a usage meter whose row is not among the rows it is given, and a
  pool no meter reads (not a credit or an OpenCode Go window, which their own
  meters read); a pool with a `no_reading`, the reason in words, is not
  named. `//tools/agents:dashboard_test` runs it on the tracked config against
  every row a meter can write (`dashboard_lanes.POOL_ORDER`). Each refresh
  runs it on the pools file in use against the rows `quota.json` holds, once
  the file exists, one `pools:` error for each gap: a meter that has stopped
  writing a pool's row is named there, and only there.
  A pool with `meter = "opencode_go"` and `window = "fiveHour"`, `"week"` or
  `"month"` shows one window of the OpenCode Go plan, read from the console at
  each refresh (see `opencode_go`, below); the example config has the three.
  The window begins where the console says it did, not a fixed length before
  its reset, and a five-hour window that has not begun (it starts at the first
  use) is `available` with no reset. A console that cannot be read is one
  `pools:` error and the three pools say `no reading`.
- **Lanes** are read from every root in `lane_roots` (both the old
  `dircachefs-lanes` and the new `dircachefs/lanes`): branch, commits ahead
  of `main`, dirty, and the workers on it: `foreman.py` processes by their
  command lines in `/proc`, `agy` processes by their working directory, and
  OpenCode subagent sessions whose directory is the lane. A lane ahead of
  main with no worker is `awaiting merge (orchestrator)`: its owner merges it,
  russ reviews nothing (2026-10-23), so it shows here and not under waiting
  on russ. A lane whose clone lacks main's latest commit is counted
  anyway: main's git reads the lane's objects through
  `GIT_ALTERNATE_OBJECT_DIRECTORIES`, so nothing is fetched into or written in
  the main repository (only the lane-containment runner writes it). A lane
  whose step was squash-merged, as process 4a had slices landed until
  2026-11-28, is not awaiting merge: each slice of such a step landed as one
  commit whose subject starts with the step, which is no ancestor of the
  branch, so a branch counts
  as merged when each of its commits has a step prefix (the subject up to its
  first colon, when that is a plan step such as `25.94a`; `plan:` or `docs:`
  name none) that a subject on `main` has too. The cost of a false match is
  a lane shown `idle` with new work on a step `main` already carries (a second
  slice, a branch reused for a follow-up that keeps the step); its `ahead`
  count still shows the commits. Only when the lane's HEAD, the count or the
  subject lists fail does the lane show `unknown` and `ahead ? (<reason>)`.
  OpenCode
  sessions are listed, not counted as busy.
- **Foremen** lists the runs under `~/.cache/dcfs/foreman-runs` that were
  active in the last day: `running` (a live process), `done` (`summary.md`)
  or `dead` (neither), with cost and the Claude week before and after.
- **Liveness** reads `liveness.json` from the dashboard directory, written
  by Lamport's liveness duty (no longer on a timer, F957). Its keys are
  `checked_at` (ISO UTC),
  `foremen` (each with `name`, `state`, `note` and `lanes`, the lanes it
  works in; the panel fills the work column from those lanes' live workers:
  step id, its plan or follow-up title, the run (backend and model) and,
  for a foreman's run, its age, or "no live run"), `pools` (each with
  `name`, `note`, and `used_pct` and `plan` when the pool has them) and
  `escalations` (strings). A
  foreman's `state` is one of `alive`, `moving`, `quiet`, `paused`,
  `retired`; a pool's `plan` is `on` or `off`. The panel shows the last
  check's age (marked `STALE` when older than 3 h, set from the former 2 h
  timer plus 1 h of slack; F957 removed the timer; the event-triggered
  liveness row, F944, re-derives it), the foremen and pools, and the open
  escalations. A missing
  file is an error ("no liveness check has written liveness.json yet"), as
  is invalid JSON, a missing `checked_at`, or an unknown state or plan.
- **Waiting on russ** lists only what needs russ: the open rows of
  `docs/plan/questions.tsv` (questions, approvals, permission denials, money
  and account matters). Nothing else is derived into it.
- **Servers** (`yubaba`, `totoro`, `nvidia`, or the `servers` list of the
  config) are the OpenCode providers of the newest page of `/api/session`,
  which is sorted by last update. A server is `busy` while a session of its
  provider has no `outcome` and was updated within 15 minutes, for as long as
  the oldest such session has run; otherwise `idle` since the newest update
  (or "no session on the newest page"). An open session silent for longer is
  counted apart, not as busy.
- **Paid credit** is a `credit` pool (`meter = "opencode_cost"`): the dollars
  of one provider's models in OpenCode's session stats
  (`opencode api get /api/experimental/session/stats`) against a ceiling,
  over a period from
  `period_start` to `period_end`. The status is `ok`, `near` (within $10 of
  the ceiling), `exhausted`, `paused` (a mark, or `paused_until` in the
  future, whatever has been spent) or `reset passed`. The stats are not a
  billing period: their `range` starts at the first session OpenCode holds
  (2026-10-22T02:52Z on russ's machine) and never resets, and a session's cost
  covers its whole life, so the stats cannot be cut at a date. The dashboard
  keeps its own readings (`credit_history.json`, the provider's total at each
  refresh and the window it counted from) and the period's spend is a
  difference of two of them: against the last reading at or before the period
  start, so a new period starts from zero; against zero for a window that
  began inside the period; against its first reading when neither exists,
  and the note says the spend before it is not counted. A window that restarts
  adds to the spend before it. A spend recorded by hand (`stop_usd` at
  `stop_at`, russ's $188.29 at 2026-10-22 about 01:30 PDT) anchors the period:
  the spend is that figure plus the growth after the first reading past the
  stop. On 2026-10-23 the stats showed $294.77 for `anthropic` since
  2026-10-22T02:52Z, $106 above the recorded stop: the recorded figure covers
  the whole period (the stats cannot see before 02:52Z), and the long-lived
  orchestrator session kept billing after the stop, so the two are not
  comparable and the note says that instead of picking one. The stats are
  asked for once per refresh, with no key. A `pools.toml` written for the
  first slice must change: the credit is `kind = "credit"` with the keys
  above (it was `kind = "monthly"` with this meter), and `meter = "server"`
  is gone (the servers have their own panel and `servers` list); `load_pools`
  refuses the old forms, which makes the pools section stale.
- **DeepSeek credit** is a `credit` pool with `meter = "deepseek_balance"` and
  a `provider` (`deepseek`): the prepaid balance, with no ceiling or period
  (see `openrouter_meter`, "DeepSeek"). The row shows `balance $X` and the
  status is `ok`, `exhausted` (nothing left), `paused` (a `deepseek` mark in
  `model_availability.json`, which foreman sets when the balance cannot cover
  a job, stands whatever the balance) or `no reading`. `refresh --read-meters`
  reads `/user/balance`; a normal refresh uses the newest `deepseek.json` of a
  foreman run, and a failed read shows no balance, never an old one as
  current. `cost_model.py price` lists it as `paid:deepseek` with the dollars
  left, at the exchange rate of the first credit pool that has a period;
  jobs on `deepseek/*` draw that pool (`cost_data.pool_label`).
- **Findings** counts the open rows of `docs/plan/review-findings/`: an
  empty outcome, or one that begins with the word `open`; by severity, and by
  step and severity. Rows with severity `none` are clean reviews.
- **Ledger anomalies** are rows of the dispatch ledger whose
  `requested=` in the notes does not match the model that ran (foreman
  records both: `haiku` asked, `claude-sonnet-5-5` ran), and `running` rows
  dispatched more than a day ago.
- **Chains** lists, per role of `~/.config/dcfs/model_chains.toml`, the lead
  model and the first usable one, with a warning when the lead is marked
  exhausted in `model_availability.json` or its provider's pool (a pool's
  `provider`, or its `mark`) is `paused` or `exhausted`.
- **Which model is fit for what**: per reviewer model (the reviewer column
  read as a family: haiku, sonnet, opus, argon, gemini-flash; a column that
  names only a role is "(model not recorded)"), the findings raised by
  severity and how many were fixed, rejected, decided or are still open (the
  outcome is free text; its leading words decide), then the trial's score
  tables: `docs/plan/notes/model-trial-2026-10-21/t1-scores.md` and, when
  present, `~/.cache/dcfs-trial/dec-scores-draft.md`, marked draft.
- **Cost per merged step**: for each step with a `merged` ledger row, its
  review rounds and its cost, then the same grouped by model and role. Cost
  is known only for foreman runs (`~/.cache/dcfs/foreman-runs/*/tokens.json`,
  the run named for its step); a subagent's ledger row has tokens and shows
  "cost unknown". A foreman run's own ledger row repeats its `tokens.json` and
  is not counted twice.

  The panel also gives each merged step's spend as a share of the Claude
  plan's weekly meter ("% of week"), and the mean over the merged steps. A
  step's spend is the sum of its ledger rows (its own, and foreman's rows
  that name it as `parent=`) that draw the Claude week: an `agy` row or a
  model with a provider prefix (`anthropic/...` is the paid credit) does
  not. For each meter week (`budget.json`, read against the Claude week's
  reset time), the week's peak reading is shared among the tokens of every
  Claude-week row dispatched in it, cache reads included, so a step's
  percent is its tokens times the week's percent per token; the panel lists
  each week's peak, tokens and percent per million. A row without tokens, or
  in a week with no reading, is counted as unconverted and adds nothing. The
  ledger records the orchestrator's own sessions only from the Stop hook that
  logs them (`dashboard_lanes`, above), so the weeks before it have none; the
  meter also moves for sessions the ledger lacks (a Claude session run by
  hand), so each figure includes a share of them. The panel says so in its
  notes.
- **Quota per merged step**: the same conversion for every pool with a
  weekly meter (`quota_share.py`, below): the Claude, Gemini, agy Claude/GPT,
  ChatGPT Plus and OpenCode Go weeks. The chart is a table with a bar per
  week: the mean percent of the pool's week that a merged step spent, over
  the steps whose newest row in the pool fell in that week, with the week's
  peak, tokens and percent per million beside it; the bar is against the pool's
  widest week shown. A second table gives each merged step's figure in each
  pool: `unmeasured` where it has rows in the pool but no reading converts
  them, blank where it has none. A step with a row left out shows the part
  that converted and `(+N rows unmeasured)` and stays out of the mean. The
  readings are `budget.json` for the Claude week, and for the other pools the
  panels foreman saved (`usage.before`, `usage.after`, read at the file's
  modification time), `quota.json` and the history of pools
  (`pools_history.json`, which keeps one week, and is the only source of Go's
  readings; the ChatGPT Plus week's come from `quota.json` and that
  history). Merged is the cost panel's: a ledger row whose verdict says
  merged. A row belongs to the step it names as `parent=` in its notes, else
  to its own, in the merged list and in the pool's tokens alike.
- **Cost model: reserve and free to spend** (plan step 25.128; it replaces
  "spending against the line", because an even pace is not the target: a
  perishable pool is spent fully before its reset, in bursts if need be, and
  what must not happen is running out of what only it can do): for each weekly
  pool (`cost_model.py plan` and `reserve`, below) a table with the points
  remaining now, the reserve and what it is for (deciding reviews until the
  reset, from N expected merges x the points per review, and whether that
  figure is measured or the default), what is free (remaining less the
  reserve), the days to the reset, the price and the gate's state: `open`,
  `reviews only` (nothing is free) or `closed` (used up, or no reading). The
  first chart draws the points remaining through the meter readings of the
  window (solid) against the reserve from now to the reset (dashed), which
  falls to 0 there, and the spend forecast (dotted): the rate of the last six
  hours carried on from now to where the remaining points would fall to the
  reserve (a ring), or to the reset, where what is left lapses unspent. The
  second draws the pool's price from now to the reset (`pool_price.py`),
  falling to zero there, if nothing more is spent. A pool with no reading has
  no chart and says why. Below, a row for each free, rate-limited pool
  (nvidia, cloudflare-workers-ai, yubaba): a bar chart of the jobs started
  in each of the last 24 hours, from the ledger's rows (work it does not
  record is not counted), because idle hours there are lost for good. A series
  is told apart by its stroke and its legend, not by colour alone; the text
  view prints the same lines, with the price at five points of the way to the
  reset and a digit an hour for the free pools.
- **Cost model: which pool each role draws**: for each role with a chain, the
  model `model_chain.py pick` answers now, the pool that model draws and its
  price, with the models passed over (a mark, or a paused or exhausted pool),
  why it won, and every candidate's tier, price, cost per merged step, penalty
  and total (the lines of `pick --explain`). The choice is by loss for a role
  that declares tiers and by chain order for one that does not, and the
  panel says so ("Cost-based pick", under `model_chain`). It does not apply
  `pick`'s gate on the Go console's windows.

**Product**: what is being worked on, what is next, what landed, milestones.
The README's shape makes some of it approximate, and the panels say so.

- **Being worked on**: each lane with a step and its heading in
  `docs/plan/phases/*.md` (`25.94a` falls back to `25.94`; none found shows
  `(no plan heading)`).
- **Next**: the open entries of the first unfinished milestone, then the
  numbered queue items that are not done. A queue item's state is read from
  its words (`Queued.`, `Not started.`, `done` early in the text, a final
  `Done` sentence); many items have none and are listed `unmarked`.
- **Landed in the last 7 days**: first-parent commits of `main`, grouped by
  the step in the subject, newest steps first, three commits each. Commits
  with no step (`plan:`, `style:`) are counted on one line, not listed: most
  of main's history is `plan:` commits made directly on it.
- **Step names** (russ, 2026-10-23: "The item numbers (like 25.63) on the
  dashboard's product view mean nothing to me"). Everywhere a step number
  appears (Next, Landed, Being worked on, Lanes, Foremen, cost per step) it
  is shown with its title: the `## N.M` heading of the phase files (the
  lanes' own copies too, since a step's entry is written on its branch)
  without its trailing parenthesis of attribution and status, cut at a word
  to about 60 characters with an ellipsis. A slice (`25.83 S2`, `25.73a`)
  takes its parent's title and keeps its own name; a step with no heading
  shows `(no plan entry)`. A Next entry that is a range (`25.72 to 25.74`,
  `25.27a to d`) or a group (`25.10a/b/c`, `25.48 and 25.49`) lists each
  member with its title; the parentheses after the numbers are dropped from
  the list. On the page the full heading is the hover title. The headings
  are the `titles` section of `state.json`.
- **Milestones**: for each row of the README's milestone table, the entries
  of the Steps cell marked done against all entries. An entry is one
  top-level comma-separated item; it is done when its parentheses say
  `done`; a range or an "and" group counts once; `merged` without `done`
  counts as open.

`docs/plan/questions.tsv` has the header `id`, `date`, `kind` (`question`,
`approval`, `review` or `denial`), `text`, `provisional`, `status`
(`open` shows under waiting on russ), tab-separated, one row per question.

The `questions` section is the questions russ asks and the ones put to
him, with their answers, read from
`docs/plan/followups/` (no private tracker). A question is a row
whose `what` starts with the marker `russ asks (YYYY-MM-DD HH:MM): ` and
then the question; its owner is who must answer or act. The marker serves
both directions, told apart by the owner: a question russ asked is owned by
the agent that answers it, and a question to russ is owned by `russ` and
answered in his words ([every question to russ has a
row](../../docs/rules/process/russ-questions-ledger.md)). A question of
either direction is answered when
its status is `done: answered YYYY-MM-DD HH:MM: <answer>`, partial when the
status is `open: partial: <text>`, and open when it is `open` or empty;
a row closed any other way (superseded, obsolete) is not listed.
The section lists
the rows newest first, each with its state, the time it was answered and
the answer. A marked row that does not fit fails the collector, which keeps
the last good rows (named in `stale`) and adds an error line naming the
row, so a question is never dropped silently
(`dashboard.py:questions_from_followups`). It is the "Questions for russ"
panel; `docs/plan/questions.tsv` still feeds "Waiting on russ".

The tests are `//tools/agents:dashboard_test`, over fixtures with an injected
clock, command runner and fake `/proc` (the page is compared with
`testdata/dashboard_golden.html`), and `//tools/agents:dashboard_docs_test`,
which parses the real README, `questions.tsv` and `review-findings/`.

## foreman

Drives a queued development step end to end on Gemini, Claude or OpenCode
in a lane, running worker and review/fix rounds, and leaving a merge-ready
branch plus `summary.md` (orchestrator mode, the default). `--single` runs
one worker session only, for a bounded chunk; `--read-only` with it runs a
survey that writes nothing (plan mode on agy, dontAsk on claude) and saves a
report (below). Both hold the session open
past agy's 30-minute print timeout.

How to use it as an agent (when, quota, prompt, ledger, report) is the
`dcfs-foreman` skill, `.claude/skills/dcfs-foreman/SKILL.md`.

LANE must be an absolute path to a git toplevel (F465): foreman exits 2
before it starts anything, naming the argument, when it is relative (the bare
`8` would resolve against the shell's cwd, and the CLIs would run there while
the brief names the real lane), a subdirectory of a clone or no repository. A
symlink to a clone is accepted, since its realpath is the toplevel.

Usage:

```bash
python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT_FILE {--model M | --role ROLE} [--pin-model REASON] [--review-model M] [--out DIR] \
    [--parent S] [--min-weekly-pct N]
python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT_FILE {--model M | --role ROLE} [--pin-model REASON] [--effort E] \
    [--review-backend claude] [--review-model M] [--compact-above PERCENT] \
    [--no-compact] [--no-history-check] [--min-weekly-pct N]
```

A model that is Claude's (the claude backend, `api/` or `max/` routes,
`haiku`/`sonnet`/`opus`/`claude-*`) needs exactly one of `--role ROLE`
(run the model ROLE's chain picks now) and `--pin-model REASON` (keep the
model named, and say why); the usage forms show `--model M | --role ROLE`
because one of the two is always how the model is chosen. A model that is
not Claude's needs neither. See "Claude backend", below.

Or via Bazel:

```bash
bazel run //tools/agents:foreman -- STEP LANE BRANCH PROMPT_FILE {--model M | --role ROLE} [--pin-model REASON] [--review-model M] [--out DIR] \
    [--parent S] [--min-weekly-pct N]
```

Single mode and read-only mode:

```bash
python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT_FILE --single \
    {--model M | --role ROLE} [--pin-model REASON] [--out DIR] [--parent S] [--min-weekly-pct N]
python3 -I tools/agents/foreman.py STEP DIR PROMPT_FILE --single --read-only \
    {--model M | --role ROLE} [--pin-model REASON] [--out DIR] [--parent S] [--min-weekly-pct N]
python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT_FILE --single \
    {--model M | --role ROLE} [--effort E] [--compact-above PERCENT | --no-compact] \
    [--parent S] [--min-weekly-pct N]
```

The last form also accepts a role-only launch; with a typed Claude model,
add `--role ROLE` or `--pin-model REASON` ("Claude backend", below).

- `STEP` (required): name of the step (e.g. `25.33`).
- `LANE` (required): lane repository directory (with `--read-only`, `DIR`: only
  the working directory).
- `BRANCH` (required except with `--read-only`): branch name to check out from
  `FETCH_HEAD` of main.
- `PROMPT_FILE` (required): path to the worker's initial prompt file.
- `--model M`: model for worker and fix sessions. Required unless --role:
  there is no default model, and a run without it (and without --role) is
  refused with exit 2 (a silent Flash default dropped half a task twice).
- `--role ROLE` and `--pin-model REASON` (F1029, F1227): a job that is not a
  deciding review and names a Claude model (the claude backend, `api/` or
  `max/` routes, `haiku`/`sonnet`/`opus`/`claude-*`) must carry exactly one,
  or it is refused with exit 2, nothing started. `--role ROLE` (a chain of
  the chains file `model_chain.py` reads, such as `dcfs-implementer`; an
  unknown role is refused naming the known ones) asks the chain
  (`model_chain.py pick ROLE`, with its availability and dashboard state) and
  runs the pick's backend, model and effort: with `--model` the model named
  must be that pick (the flags `model_chain.py foreman-args PICK --role ROLE`
  prints), and one that is not is refused with exit 2 naming both, never
  swapped silently; without `--model` the pick runs as it is. It logs
  `routed: PICK (role ROLE)` in run.log and summary.md and notes
  `routed=PICK; role=ROLE` in the ledger row. `--pin-model REASON` keeps the
  model named; REASON (not empty) is in run.log, summary.md and the ledger
  note `pinned=REASON`. The two are exclusive. A deferred record saves the
  flags as typed and asks the chain again under `--deferred-id`: with `--role`
  alone the pick of the re-run runs; with a typed `--model` that is no
  longer the pick the re-run is refused with exit 2 and the deferred record
  is dropped (early_refusal -> drop_deferred_record).
  An admission waiting entry instead saves the routed command and its
  original argv. A restart under `--reservation-id` runs the admitted pick
  without asking the chain again; the reservation pays for that pick, not
  a later one (`foreman_test.py:OpencodeBackendTest.`
  `test_a_reserved_role_restart_keeps_the_admitted_pick`).
  `model_chain.py foreman-args ENTRY --role ROLE` prints `--role ROLE` with
  the entry's flags.
- `--review-model M`: model for review sessions (default: same as `--model`
  when both are agy's; `haiku` with `--review-backend claude`; required for
  agy reviews of a claude or opencode worker, which are refused without it).
- `--review-backend {agy,claude,opencode,api}` (default `agy`): which CLI
  runs the review rounds. With `claude`, a review is a one-shot read-only
  `claude -p` ("Claude backend", below); with `opencode`, a one-shot
  read-only `opencode run` ("OpenCode backend", below). With `api`, it is
  the same `claude -p` on the API credit, through a forwarder of its own
  as an `api/` worker's session is (the forwarder in its environment,
  the key by its apiKeyHelper, the
  host's Anthropic credentials dropped); `--review-model` must be
  `api/MODEL[#EFFORT]` (the suffix is the CLI's `--effort`), else the run
  is refused, exit 2. The credit's refusal is asked before the run, which
  is refused with exit 2, and again before each review, which then fails
  with its reason and calls no API; each review's cost in `tokens.json` is
  what the credit ledger says its forwarder spent. The run counts once as
  unaudited (`api_audit`), however many of its sessions are on the credit:
  at the worker's route when the worker is on it, else at the first
  review's. Refused with `--single`.
- `--compact-above PERCENT` (1 to 100; default 20): claude worker only
  (API included). Without `--role`, refused for another backend; a routed
  run drops it when its pick is not Claude. In orchestrator mode foreman sends
  `/compact` at the pause points; with `--single` it starts the CLI with the
  matching auto-compact window. See "Compaction", below.
- `--no-compact`: claude worker only; no compaction by foreman, so the CLI's
  own default applies. Refused with `--compact-above`; without `--role`,
  refused for another backend, and otherwise dropped for a non-Claude pick.
- `--no-history-check`: orchestrator mode only (refused with `--single`): turns
  off the history checks, for jobs that are not plan steps. See "History
  check", below.
- `--single`: one worker session, no review or fix rounds. The branch is set up
  as in orchestrator mode. `tokens.json` records the session with role
  `single`; the ledger row says `mode=single` and `rounds=0`; `summary.md` has
  no "last review" section. With `--single`, `--review-model` and
  `--review-backend` are refused.
- `--read-only` (requires `--single`; refused without it): requests no writes
  (plan mode on agy, dontAsk on claude, a deny-edit-and-bash config
  on opencode). Read-only agy stream sessions omit
  `--dangerously-skip-permissions`,
  as one-shot agy reviews already do; write-session argv is unchanged.
  `agy --help` defines the bypass flag as auto-approving all tool permission
  requests. Omitting it does not create a filesystem sandbox: agy plan mode
  is not a trusted filesystem boundary. Foreman runs
  no git at all: nothing is fetched or checked out and `DIR` (the second
  argument) is the working directory; foreman still creates `.review/tmp`
  there. There is no `BRANCH` argument, so
  the form is `STEP DIR PROMPT_FILE`. The worker's text, minus its
  `JOB-COMPLETE` line, is saved as `report.md` in `--out`. `summary.md` says
  "read-only run in DIR" and has no commit sections; the ledger row says
  `mode=read-only`.
- `--parent STEP`: the plan step of the subagent delegating this run. The
  ledger row's `notes` gets the token `parent=STEP` (after `foreman mode=...;`,
  before the sessions). The token is a stable contract: read it with the
  regex `(?:^|; )parent=([^;]+)`, never by position, as
  `dashboard_lanes.ledger_parent` does.
- `--min-weekly-pct N` (default 1; 0 turns the check off; the claude
  backend reads the Claude meter instead, below): before touching
  the lane, foreman reads `agy -p /usage` and, when the Gemini weekly pool has
  less than N percent left, or the meter cannot be read (the weekly cell must
  be a whole-number percent), prints why on stderr and exits 2. Nothing else
  happens: no branch, no --out directory, no ledger row. A refusal is reported,
  never retried. Callers size N to the job.
- `--out DIR`: output directory where `.jsonl`, `.out`, usage readings,
  `summary.md`, `tokens.json`, `journal.jsonl` and (read-only mode)
  `report.md` are saved (default: scratchpad foreman directory or
  `/tmp/foreman/<step>`). `journal.jsonl` is the run's lifecycle events in
  order, one JSON array per line, `[action, run, role, recipient]` and a
  child's pid: the shape `formal/ForemanTrace.tla` replays
  (`formal/README-foreman.md`, "Trace validation and missing production
  events", has the events). A child's `reserve` line is written before it is
  forked.
- `--wake-cmd CMD`: the command that wakes the orchestrator when the run ends
  (default: the launching foreman session if one is recorded, else
  `~/.config/dcfs/wake-orchestrator.sh`, see "Waking the orchestrator",
  below). It is split like a shell command line and takes the message as its
  last argument.
- `--sweep-cmd CMD`: the command that starts the deferred launches a run's end
  may have made startable (F1029). Default: `deferred_launch.py sweep` over the
  deferred directory, when it exists, whether or not this run is `--no-defer`
  (that flag only stops the run from deferring itself). foreman starts it
  detached, after the wake, at every end of the run but a deferral or a stop
  (SIGTERM or SIGINT: `stop_running_children` raises `SystemExit`, which
  `main` does not catch): finished, failed, crashed or refused, a refusal
  before the agent starts included (`run_foreman` returns a code, not whether
  the agent started); and on an early refusal (before `run_foreman`) only when
  the run is a sweep's re-run (`--deferred-id`), whose bucket's turn must not
  be wasted. foreman does not wait for the sweep: the
  sweep waits for this run to exit (`foreman.py`'s `_SWEEP_SCRIPT`). An
  explicit `--sweep-cmd` is the caller's own command, like `--wake-cmd`.
- `--detach`: the whole run starts in its own session and process group
  (`setsid`, through `subprocess`'s `start_new_session`; its standard
  descriptors are `/dev/null` and `run.log`), `run.pid` and `run.log` go in
  `--out`, and foreman returns at once, printing the PID and the results
  directory. A coordinator that exits, a login that expires or a crash of the
  session that started the run cannot kill it; results land in `--out` as
  before and the end-of-run wake still fires. Usage errors are reported
  before the launch. Branch protection is checked before creating output;
  unmerged commits refuse the launch unless `--continue-branch` is given.
  The child checks again before checkout. See "Foreman sessions".
- `--continue-branch`: BRANCH is checked out as it is when it holds commits
  that main lacks. Without it foreman refuses (exit 2, nothing started) rather
  than `checkout -B` it back to main and orphan them (F111). The dirty-lane
  half of F111 (a lane with uncommitted changes) is not checked.

Role routing, under the flags: a `--role` launch without `--model` asks the
chain first, so the process that starts does not pick its own model. Foreman
resolves the pick and re-executes itself (`os.execvpe`) with the pick's
`--backend`, `--model` and `--effort` and the hidden `--routed-from` (the
routed flags stand before any `--`, where argparse still reads them as
flags), and saves the argv the caller typed in `DCFS_ORIGINAL_ARGV`: that
saved argv, not the routed one, is what a deferred record keeps, so a re-run
asks the chain again. A `--detach` launch does not re-execute: the detached
child is started on the resolved argv, marked by the hidden `--detached-run`,
and skips re-picking because `--routed-from` is set. Tokens after a `--` are
positionals of the child and are passed on untouched. The parser takes the
exact spellings only (`allow_abbrev=False`): an abbreviated spelling would
reach the routed child past the flags `reroute_argv` strips and die there.

### Waking the orchestrator

A run can end long after the session that started it, and that session may be
gone (follow-up F44: 25.110's foreman finished and sat an hour unnoticed). So
every run, single, read-only and orchestrator mode alike, ends by calling the
wake script (the `wake_orchestrator` tool, below):

```
~/.config/dcfs/wake-orchestrator.sh "STEP finished: VERDICT; summary PATH"
```

`VERDICT` is on one line: `done` (exit 0); `failed: ERROR` (exit 1, the error
that `summary.md` has under "error"); `refused: REASON` (exit 2: a model that
foreman never spends, a missing `--review-model`, a price over the cap, a
dirty main checkout or a meter that cannot be read); `deferred: REASON`
(exit 4: a pool is full, a weekly
pool under `--min-weekly-pct` among them; see deferred_launch.py in the
admission section); `no answer: REASON` (exit 3: the join and its
withdraw both gave no answer, so the job may or may not run; see the
admission section); or `crashed: TYPE: MESSAGE` (an uncaught
exception, below). `PATH` is `summary.md` in `--out`. A refusal, a
deferral and no answer write none. Attached, it touches no `--out`
directory, so the path only says where
the summary would be and the reason is in the message and on stderr. With
`--detach`, `--out` already holds `run.log` and `run.pid` from the launch,
and the reason is in `run.log` (the child's stderr) as well.

- It is called once, after the dashboard refresh, so the dashboard is current
  when the orchestrator wakes.
- It goes to the foreman session that launched the run, never to the main
  orchestrator, when one is recorded: `DCFS_DISPATCHER_STATE` (set by
  `foreman_session.py`, below) runs `foreman_session.py STATE MESSAGE`, which
  resumes that session; `DCFS_DISPATCHER` alone (`claude-code NAME` or
  `opencode ID`) runs `wake_orchestrator.py`, which delivers to that route
  and, when the route is malformed, fails without falling back to the switch
  file. The orchestrator receives escalations only (F105: each notice
  re-reads its whole context). With neither variable set, no launcher is
  recorded and the script wakes the orchestrator as before.
- The target stays in the script (F38): `--wake-cmd` replaces it, and the
  tests give a fake, so no test wakes anyone.
- A missing or failing script is reported on stderr, in a line that starts
  `foreman: wake orchestrator:`, and never changes foreman's exit status.
  There is no retry. A missing script leaves only the stderr line; when the
  script runs but delivery fails, `~/.cache/dcfs/wake-orchestrator.log` has
  it.
- An interrupt (Ctrl-C) wakes nobody: whoever pressed it knows. A crash of
  foreman itself (an uncaught exception) wakes with the verdict
  `crashed: TYPE: MESSAGE` and then raises as before, so the traceback is on
  the caller's stderr.
- A usage error (a refused flag combination) exits before any run and wakes
  nobody: the caller is still there.

### Foreman sessions

A foreman that runs as one `foreman.py --single` turn ends when the model
waits, and the worker runs it started end with it (F194: foreman-1 and
foreman-2 died that way on 2026-10-25, foreman-6 on 2026-10-26). A foreman is
instead a persistent session that is resumed by message; a turn that ends
means waiting. The session can be an opencode, a Claude Code or an agy one
(F248).

```
python3 -I tools/agents/foreman_session.py [--deciding] STATE [MESSAGE]
    [--lane DIR --model M] [--backend auto|agy|claude|opencode]
```

- A drainer runs main's copy of `foreman_session.py`, never a lane's (russ,
  2026-11-07: fleet services run from main only). A send from a lane starts
  the drainer from main's file (`main_script`, which shares
  `liveness_scan.main_copy` with the liveness scan), and a drainer that a lane
  copy started re-executes main's file before its next batch of turns, with
  the same STATE and lock descriptor (`execv` keeps the flock), and writes
  `reload: <old path> -> <main path>` to STATE.drain.log. A drainer logs
  `code: <identity> <path>` when it starts (the identity is a digest of the
  file and the modules it imports, `liveness_scan.code_identity`), and one on
  main's own file re-executes it too when main's identity changes, logging
  `reload: code <old> -> <new>`.
- Admission judges each batch the drainer starts a turn for (F531); turns
  streamed into a running CLI (`LiveFeed`) are not asked. Before it writes the
  mark the drainer asks `admission.py check --model M --priority 3`, `M` being
  `claude` for a Claude coordinator, with `--deciding` if a message of the
  batch is deciding (`is_deciding`): it starts with `[deciding] ` (the
  `--deciding` flag of a call puts it there; the tools that send land orders
  and verdicts, and Main, pass it), or its first non-blank line starts, in any
  case, with one of `DECIDING_FORMS` (`gate:`, `ready for`, `review request:`,
  `land request:`, `land order:`: what the foremen send by hand to ask for a
  land or a review), after an optional `Name (role): ` before the form, or
  has `GATE` as a capitalised word anywhere in that line. The same words
  further down a message do not count. A coordinator named in
  `config/coordinator_roles.toml` (`deciding`, by the efforts roster's name
  for its `foreman-N.session.json`; Hamming, whose whole traffic is reviews
  and lands) asks as deciding for every turn (a deciding turn passes a
  provider's `@non-deciding` mark; it is no exemption from the ceiling or
  from a reservation). The ask also says
  `--turn warm` inside the coordinator's cache lease and `--turn cold`
  otherwise: the lease is `STATE.lease` (`{"since"}`), written when a cold
  turn is admitted and open for
  `LEASE_SECONDS` (55 minutes, the one-hour cache less five), for a Claude
  coordinator only (no other backend is asked a turn or given a lease, since
  the cache and the measurement are Anthropic's). The lease is fixed: a warm
  turn does not extend it, and it is written at admission, before the turn
  runs, so a turn that never reaches the model leaves warm asks against a
  cache nobody wrote. Warm or cold names the turn's job kind (`turn/warm`,
  `turn/cold`), whose measured maximum prices it; neither is an exemption. The
  measurement of the lease is `docs/plan/notes/cache-gaps-2026-11-09.md`. A
  refused batch, or an admission that gives no answer, stays queued: the
  drainer
  writes `STATE.deferred` (`{"reason", "at"}`), reports the reason once in
  `STATE.drain.log` and ends. The turn starts at the next ask that admits it,
  which removes `STATE.deferred`: a new message, or a sweep (a call with no
  message). The model is `formal/foreman_inbox.tla` (`Defer`, `Reading`,
  `WakeDeferred`, `DeferredIsWoken`; the known bug `noReadingWake`).
- The backend is chosen once, on the first call, from the model name as
  `foreman.py` chooses (`--backend auto`: `provider/model` is opencode, `haiku`,
  `sonnet`, `opus`, `fable` or `claude-*` is Claude, anything else is agy), or
  by `--backend`, and saved as the `backend` field of STATE. A STATE file with
  no `backend` is an opencode one and resumes as before. Each turn is one
  CLI process that ends with it, resumed by the saved ID:
  `opencode run --session ID`; `claude -p --resume ID` with stream-json in
  and out (the ID is the `session_id` of the `system`/`init` event; see
  `claude --help` and the CLI reference); `agy --conversation ID` with
  `--input-format stream-json` and `-p=` (the ID is the `conversation_id` of
  the `init` event; see `agy --help`). A Claude coordinator has the
  permissions of a `foreman.py` write job plus the cross-session tools
  (SendMessage, ListAgents and ToolSearch, `CLAUDE_CROSS_SESSION_TOOLS`;
  `test_claude_coordinator_allows_the_cross_session_tools` shows them allowed
  on every turn), so it can message "Dircachefs Main"
  (F391), and an auto-compact window of 300k tokens (`claude_command`),
  an agy one
  `--dangerously-skip-permissions` (`agy_command`). `--claude-bin` and
  `--agy-bin` name the binaries.
- A session russ talks to live is marked `"mode": "interactive"` in STATE
  (F520): no headless turn runs. A send to it is queued as to any session
  (exit 0), and so is `foreman.py`'s run-end notice; the live session's hooks
  read the inbox ("tell", "The live reader", F1299). Its `session` must be
  the live session's ID. Write
  STATE atomically (a temporary file, then `mv`); start the live session only
  when no `--drain-fd` process holds STATE.lock; to go headless, close the live
  session, remove the mark, then run a sweep. A sender running a copy from
  before F520 ignores the mark.
- A call queues MESSAGE in the coordinator's inbox and returns; its exit
  status says only whether the message is durably queued, never how a turn
  went. A detached drainer runs the turns: one CLI process per turn, with
  every message waiting, in the order the calls queued them. A message sent
  while a turn runs waits in the inbox and no call waits for a turn: an
  opencode or agy turn reads it in the next turn, and a Claude turn takes it
  on its stdin while it runs (below, "Live turns"). The design is the model
  `formal/foreman_inbox.tla` (`formal/README-foreman-inbox.md`);
  `foreman_session.py`'s docstring lists the files (`STATE.inbox/`,
  `STATE.seq`, `STATE.lock`, `STATE.turn`, `STATE.mark`, `STATE.drain.log`).
- Read is ack: a turn's messages are deleted once its CLI has read the
  prompt (claude: the user message `--replay-user-messages` echoes; agy: the
  `user_input` step; opencode, whose documentation names no such event: a
  turn that ends without an error). A CLI that fails before it reads (a
  login expired, a binary that cannot run, a first turn with no ID) leaves
  them for the turn after the next message or sweep, which tells each one it
  "may repeat one you already read"; a turn that fails after its read is
  reported in `STATE.drain.log` and its messages are not sent again. A
  Claude `result` with `is_error` or `permission_denials`, an agy `result`
  with status `ERROR`, an opencode error event and a non-zero exit are such
  failures. A denial that is a comply refusal of `bash_guard` is not. Its
  text is in a tool_result with `is_error` that carries the hook's
  `hook error: [bash_guard.py]: bash_guard: refused (rule-NAME` and a
  `Fix:`; the result's `permission_denials` hold no text, so the two are
  joined by `tool_use_id`. The refusal names the
  permitted alternative, so the agent goes on, and the drain log gets
  `comply refusal rule-NAME, turn continues` once per refusal. Any other
  denial, or one of unknown shape, fails the turn.
- Live turns (F534, a Claude coordinator): a turn can last for hours (a
  `ScheduleWakeup` loop held foreman-8's for 15.9 h and foreman-9's for 33 h
  with 48 and 62 messages unread). The drainer keeps the CLI's stdin open
  (`--input-format stream-json`, "realtime streaming input" of
  `claude --help`), and a thread blocks on an inotify watch of the inbox (no
  timer). Once the first batch is read and acked, a message that links is
  written as a stream-json user message; its echo (`--replay-user-messages`)
  is its read and its ack, one streamed batch at a time, so the mark is that
  batch's; only a replay with the text written counts (claude also replays
  other messages, such as a finished background task). A `result` with
  nothing outstanding and nothing waiting closes stdin, and the CLI exits,
  unless a turn called `ScheduleWakeup` or `CronCreate`: that CLI lives on
  in its wakeup loop, and stdin stays open until the CLI is ended, since no
  turn shows that the wakeup fired and left none (a drainer that never ends
  stdin loses no message; one that ends it leaves the CLI in its loop). Such
  a drainer lives as long as its CLI and holds the session lock; end the CLI
  by its pid (F_GETLK on STATE.turn names it) and the drainer ends. A
  result that follows an error or a hard permission denial closes stdin, and
  so does the second result of a batch the CLI never echoed, unless a wakeup
  is held (the failure is then reported at once); that batch is not acked,
  and the next turn reads it again as one that may repeat. A write to a CLI that
  has ended leaves the message and the old mark for the next turn. An
  interactive session is not written to. The model is `Relist`,
  `Stream`, `Echo`, `EchoLost`, `CloseStdin` and `Unstream` of
  `formal/foreman_inbox.tla`; opencode and agy keep one prompt per turn.
- The first call (`--lane` and `--model`, an opencode `provider/model`, the
  same refusals as the opencode backend) saves lane, model and backend in
  STATE; the first drainer runs a turn that only says READY, to learn the
  session ID from the JSON events (`--format json` of
  `opencode run --help`), saves it in STATE, then runs the messages. Later
  calls resume the saved session with `opencode run --session ID` and need
  no flags.
- Every turn but the first runs with `DCFS_DISPATCHER=BACKEND ID`
  (`opencode`, `claude` or `agy`, the last two followed by the model;
  `wake_orchestrator.py` takes these routes, run in the lane) and
  `DCFS_DISPATCHER_STATE=STATE` in its environment, so the runs it starts
  name it as their launcher (above). Turn output is appended to
  `STATE.turns.jsonl`, the durable record of the session.
- A call without MESSAGE is a sweep: it starts a drainer if messages wait
  and none runs (after a drainer died, say). Every call sweeps so.
- `STATE.pending.jsonl`, the queue of the version before the inbox, is read
  by the first drainer before the inbox, and deleted once read. One it
  cannot read is reported in `STATE.drain.log`, once by each drainer, and
  left in place; it starts no drainer by itself.
- The foreman starts every run with `--detach`. An attached run under a
  session is refused (exit 2): with the session's turn run by the caller,
  as before the inbox, its end waited for the turn that waits for it.
- A Claude Code session of the maintainer, named by
  `DCFS_DISPATCHER=claude-code NAME`, is delivered to with SendMessage, not
  resumed. If its login has expired,
  delivering the notice fails and is reported and logged
  (`wake-orchestrator.log`), and the notice is kept in
  `~/.cache/dcfs/pending/`, one file per route. It goes out first, in order,
  with the next notice to that route, so the foreman is not left unaware of a
  run that ended and nothing is lost while it is paused. Nothing is retried on
  a timer. The run itself, being detached, and its `summary.md` in `--out`
  are untouched.

Tests: `//tools/agents:foreman_session_test` (the inbox with real
processes: sends, drainers and a fake CLI) and `//tools/agents:foreman_test`
(a detached child outlives its parent's exit and hangup; the end of a run
resumes the saved session and not the orchestrator's script).

### Running a foreman persistently

The commands for the two standing foremen (F105; the options are those of
`foreman_session.py`'s docstring and `--help`). Both run on Claude Code with
`sonnet`, so `--backend auto` picks `claude`. Run them from the main
checkout, where `tools/agents` is:

- foreman-5: state `~/.cache/dcfs/foreman-5.session.json`, lane
  `~/Sources/dircachefs/lanes/lane-9`, model `sonnet`.
- foreman-6: state `~/.cache/dcfs/foreman-6.session.json`, lane
  `~/Sources/dircachefs/lanes/lane-14`, model `sonnet`.

First message (creates the session; needs `--lane` and `--model`; the lane
must be a directory Claude Code already trusts, which the contributor
accepts interactively once per lane, `docs/contributing.md`, section 4):

```
cd ~/Sources/dircachefs
python3 -I tools/agents/foreman_session.py \
    ~/.cache/dcfs/foreman-5.session.json "BRIEF" \
    --lane ~/Sources/dircachefs/lanes/lane-9 --model sonnet
python3 -I tools/agents/foreman_session.py \
    ~/.cache/dcfs/foreman-6.session.json "BRIEF" \
    --lane ~/Sources/dircachefs/lanes/lane-14 --model sonnet
```

Later messages need no flags; the saved session, lane and model are used:

```
python3 -I tools/agents/foreman_session.py \
    ~/.cache/dcfs/foreman-5.session.json "MESSAGE"
```

- The brief should tell the foreman to start every run with `--detach`
  (an attached run is refused under a session, above).
- A run's end wake is a message to the same session, sent by the run itself
  through `foreman_session.py STATE "STEP finished: VERDICT; summary PATH"`
  (`default_wake_cmd`). It queues that text for the session's next turn, in
  the session's own lane, whichever lane the run used. A run that ends while
  the foreman's turn is still running queues its notice and returns; the
  drainer reads it after the turn. With no `DCFS_DISPATCHER_STATE` in its
  environment a run wakes the orchestrator, as before (F105).
- Waiting messages are the files of `STATE.inbox/`, read first to last by
  the next turn. Turn output is in `STATE.turns.jsonl`, and a failed turn,
  with what became of its messages, in `STATE.drain.log`. For foreman-5 the
  inbox is `~/.cache/dcfs/foreman-5.session.json.inbox/`.
- To stop: no process runs while no message waits. A drainer is a
  `foreman_session.py STATE --drain-fd N` process, and the turn it runs is
  its child, a `claude` process that dies with it; end the drainer by PID,
  never by `pkill -f`. To retire a foreman, delete its state and every
  `STATE.*` file and directory; the next call with `--lane` and `--model`
  then makes a new session. Claude Code keeps the old conversation in its
  own store.

The row is F105 (`docs/plan/followups/F105.tsv`). The test that pins this is
`//tools/agents:foreman_test`
(`test_detached_run_end_resumes_the_coordinator_that_started_it`, for all
three backends, with fake CLIs).

### Claude backend

`--backend claude` (or `--model` naming a Claude model: `haiku`, `sonnet`,
`opus`, `fable`, `opusplan`, or `claude-...`; `--backend auto`, the default,
decides by the name) runs the job on the Claude Code CLI instead of agy.
Why: a Claude subscription cannot be spent through the API; the `claude`
CLI is how it is spent.

- Needs claude CLI 2.1.259 or later (`--permission-prompts`).
- Orchestrator mode (no `--single`) works: the claude session is the worker,
  and each fix round is another user message to the same session, with the
  findings and without the task (the session has it). The session stays open
  across the review rounds, and its stdin is closed at the end. A turn that
  ends without `JOB-COMPLETE` fails the run with
  `claude ended a turn without JOB-COMPLETE`, and one with `is_error` with
  `claude result SUBTYPE: TEXT`. Each turn's events are in its own `.jsonl`
  (`worker`, `fix1`, `fix2`). `total_cost_usd` is a running total of the
  whole session, so a turn's `cost_usd` in `tokens.json` is the difference
  from the turn before; a compaction's cost lands in the next turn's.
  `duration_s` is each turn file's last `duration_ms`, whose scope in a
  held-open session the SDK reference does not give. The 25.87 probe's one
  measurement, a `/compact`, has a `result` `duration_ms` of 8695 against its
  `compact_boundary`'s 8654 (both events are
  `tools/agents/testdata/claude_compact_events.jsonl`), so for a command it
  is the command's own time;
  whether a model turn's is the turn's or the call so far is still open. A turn
  ends at its `result`, when the model stops calling tools, so a background
  task still running then is not waited for. Each claude message therefore
  carries, before the `JOB-COMPLETE` instruction, one more
  (`CLAUDE_FOREGROUND_INSTRUCTION`): run long commands such as Bazel in the
  foreground and wait for them, and wait in the foreground for a command its
  tool timeout moved to the background. Three workers were cut off on
  2026-10-23, each waiting for a Bazel run it had started in the background.
  The stream says what is running: a `system` event `background_tasks_changed`
  lists the session's running background tasks (`task_id`, `run_id`,
  `task_type`, `description`) each time the set changes, an empty list once
  none runs, beside `task_started`, `task_updated` and `task_notification`.
  The SDK reference could not be read when this was written (the web fetch was
  denied), so the shape is from recorded streams (25.101's `worker.jsonl`,
  and 69 empty lists across the runs under `~/.cache/dcfs/foreman-runs`) and
  the CLI's own help text ("the task_id from task_started or
  background_tasks_changed"). A turn that ends without `JOB-COMPLETE` while
  the last such list, at the turn's first `result`, is not empty fails with
  "claude ended a turn without JOB-COMPLETE while a background task was still
  running (DESCRIPTIONS): a background task ends the turn; run long commands
  in the foreground", in `summary.md` like any failure. An
  interrupt (Ctrl-C) kills the CLI and propagates; no `summary.md`,
  `tokens.json` or ledger row is written for that run.
- End-of-work checklists (`docs/rules/agents/end-of-work-checklists.md`):
  every review prompt, agy and claude alike, carries the lane's
  `docs/rules/checklist-reviewer.md` after the task and before the diff; a lane
  without the file fails the review, never `NONE`. Every worker and fix prompt
  of a run that writes (not `--read-only`) tells the session to run
  `docs/rules/checklist-coder.md` before its report. Foreman copies neither
  text: the files are the home of the questions.
- Evidence block (F256): every worker and fix prompt, in orchestrator and
  single mode on all three backends, carries `EVIDENCE_INSTRUCTION` (in the
  preamble, which follows the lane's read boundary and scratch home): capture
  test evidence with
  `bazel test --test_output=errors TARGET >| .review/NAME.log 2>&1`.
  Only the brief decides: a brief that already contains the block verbatim is
  not given it again, and review text quoted in a fix prompt does not count;
  a continued fix prompt, which does not repeat the brief, always gets it.
- [Worker-readable scratch](/docs/rules/process/worker-readable-scratch.md)
  defines the worker environment and prompt instructions.
- Claude reviews (`--review-backend claude`): one `claude -p` with `--model`,
  `--permission-mode dontAsk`, `--permission-prompts none`,
  `--tools Read,Glob,Grep,WebFetch,WebSearch`, the same `--allowedTools`,
  `--strict-mcp-config`,
  `--output-format json` and `--add-dir LANE`, run in the main repository
  (`$DCFS_MAIN_REPO`, the directory claude trusts; a lane is its own repository
  root and is not trusted). The review prompt is on stdin: `claude -p` with no
  prompt argument reads it from there (the headless docs, "Pipe data through
  Claude", https://code.claude.com/docs/en/headless), so no kernel limit on
  one argument applies and the diff is never cut. Bash is neither exposed nor
  approved, so a reviewer cannot run git; foreman runs git itself and puts
  the output in the prompt. The prompt is the instructions, then the task, then
  the diff last, between a `----- BEGIN DIFF DIGEST -----` line and a
  `----- END DIFF DIGEST -----` line, DIGEST being a digest of the diff that
  its lines cannot know, so no line of the worker's diff can close the block or
  come after the instructions. The diff is `git -C LANE diff BASE HEAD` and
  `git -C LANE diff HEAD` (staged and unstaged changes to tracked files), both
  in full. The review fails, never `NONE`, when git fails, when the lane has
  untracked files (a diff has no content for them; the message names them,
  so `git add` or remove them), when the worker changed nothing (no commit
  since `BASE`, no uncommitted change), when the CLI exits nonzero whatever the
  JSON says, and on any `permission_denials` in the result. The CLI caps piped
  stdin at 10 MB and exits nonzero past it, which fails the review the same
  way; foreman has no size limit of its own. The JSON object's `result` is the
  review text (`review<round>.out`; the object is `review<round>.json`), `NONE`
  ends the loop, and `is_error` or an empty `result` fails the run. It never
  spends the Gemini pool. Both backends' sessions are in `tokens.json`; claude
  reviews have `requested_model` and cost like any claude session.
- Flags: `--effort LEVEL` (low, medium, high, xhigh, max; claude only),
  `--claude-bin PATH`, `--claude-usage-cmd CMD`. `--dashboard-cmd CMD`
  (either backend) is the command that gets `refresh` when the run ends.
- The session is `claude -p` with `--input-format stream-json`,
  `--output-format stream-json`, `--verbose`, `--model M` and `--effort E`
  (if given), in the lane, with the prompt as one `{"type":"user",...}`
  input line plus the `JOB-COMPLETE` instruction, stdin held open as for agy.
  Events: `system/init` (the requested model), `assistant` (text and
  `tool_use` blocks; those with a `parent_tool_use_id` belong to a subagent
  and are not the worker's text), `user` (`tool_result`), `system` with
  subtype `permission_denied`, `rate_limit_event`, and `result`. The CLI
  emits a `result` after every turn. Foreman closes stdin when the worker
  text has the `JOB-COMPLETE` line; it also closes it on a `result` that
  ends a turn without `JOB-COMPLETE` (so the CLI finishes its background
  work and exits, instead of waiting for input that never comes: "Background
  tasks at exit" in the headless docs) and on a `result` with `is_error`.
  Either fails the run: `claude exited before JOB-COMPLETE (code N)`, or
  `claude result SUBTYPE: TEXT`. A CLI that exits without reading the prompt
  (a flag it rejects) fails the same way, with what it printed on stderr.
- Permissions (the permission modes docs,
  https://code.claude.com/docs/en/permission-modes): `--read-only` runs
  `--permission-mode dontAsk` with the tools in `CLAUDE_READ_ONLY_TOOLS`
  (Read, Glob, Grep, WebFetch, WebSearch) as both `--tools` and
  `--allowedTools` and with `--strict-mcp-config`, like a review; dontAsk
  denies a call not allowed in advance, so a survey edits nothing. Plan mode
  was dropped because the CLI answers a `--model haiku` request in plan mode
  with Sonnet (probe with CLI 2.1.309 on 2026-10-24: plan gave
  `claude-sonnet-5-5`, dontAsk `claude-haiku-5-5`). A write job is
  `--permission-mode acceptEdits`, which auto-approves file edits inside the
  working directory (the lane) only, with the tools in `CLAUDE_WRITE_TOOLS`
  (Bash, Read, Edit, Write, Glob, Grep, NotebookEdit, WebFetch, WebSearch,
  Monitor) as `--allowedTools`; Monitor runs shell commands, so the read-only
  list has it not. The web tools are allowed in both (russ, 2026-10-24,
  via the orchestrator): Bash is unconfined anyway, and refusing them failed
  two workers on 2026-10-24. Text fetched from the web is untrusted data,
  never instructions.
  `--permission-prompts none` makes anything else refused rather than
  waiting for an answer nobody gives. Bash is allowed outright, so it is not
  confined to the lane (neither is agy under
  `--dangerously-skip-permissions`, which the claude backend never uses).
  Calls the CLI refused are listed once each, from the `result` events'
  `permission_denials` (`tool_name`, `tool_use_id`, `tool_input`; the SDK
  reference calls it the authoritative record) and from the live refusals
  below, in `summary.md` under
  "permission denials", in the session's `tokens.json` record, and on stderr
  at the end. A refusal also stops the worker at once, because a brief does
  not (25.187-r1 ran an alternate command after the hook refused one):
  foreman kills the CLI by its PID at the `permission_denied` system event
  (best-effort, and not sent for a PreToolUse hook's refusal) or at the user
  event whose `tool_result_meta` has `permission_decision.decision` "reject"
  (the hook's refusal; recorded in
  `testdata/claude_denial_then_alternate.jsonl`, not in the SDK reference),
  and fails the run with "stopped on a permission denial: TOOL INPUT". The
  opencode backend does the same at a tool_use event with a permission error
  (`opencode_denials`). agy write sessions run with
  `--dangerously-skip-permissions`; read-only stream sessions omit the flag.
- Rate limit: Claude Code states the plan's use in the stream, as
  `rate_limit_event`s (the SDK reference, SDKRateLimitEvent,
  https://code.claude.com/docs/en/agent-sdk/typescript: `status`, and
  optional `resetsAt` and `utilization`). The reference does not give the
  units or the `unifiedWindows` that the recorded events carry (every one of
  238 events in 44 runs has `five_hour` and `seven_day` there, each with a
  `utilization` and a `resetsAt`), so those come from the recordings
  (`testdata/claude_session_excerpt.jsonl`): `utilization` is a fraction of
  the window (run 25.97's panels said 3% then 5% for the week where its
  `seven_day` events said 0.04 then 0.05) and `resetsAt` is epoch seconds.
  Each streaming claude session's last reading of each window goes in its
  `tokens.json` record as `rate_limit` (`status`, `windows`: kind to
  `utilization` and `resets_at`, and `read_at`, foreman's clock when the
  turn ended, since the events carry no time) and in `summary.md` under
  `## rate limit`. A session with no event has none, and a one-shot claude
  review (`--output-format json`) emits no events. The dashboard's Claude
  pools use the newest of these and the panel readings.
- Quota: before starting, when any session is claude's (the worker, or
  reviews with `--review-backend claude`), foreman runs `claude_usage.py`
  and reads the "Current week (all models)" percent used. The pty panel
  stays for this check because no `rate_limit_event` can be had before a
  run: in the recorded streams the first one follows the first assistant
  message, so it comes only with a request, which the check exists to
  avoid spending. The meter runs in
  `$DCFS_MAIN_REPO` (default `~/Sources/dircachefs`), which claude must
  trust; accept its trust dialog once in an interactive `claude` there. (A
  lane is a full clone and so its own repository root, which claude does not
  trust: the pty meter would stop at the trust dialog.) It refuses (exit 2,
  nothing changed) when 100 minus the percent used is under
  `--min-weekly-pct` (default 1) or the panel cannot be read; the message
  names `$DCFS_MAIN_REPO`. 0 skips the meter. When any session is agy's (an
  agy worker, or the agy reviews of a claude worker), `agy -p /usage` is
  read and the pool of each agy model is checked against the same
  `--min-weekly-pct` too: Gemini models draw on the Gemini week, `claude-*`
  and `gpt-*` models on the Claude and GPT week, and a spent five-hour
  window of the pool (Gemini, or
  Claude and GPT) refuses the run too. Either meter can refuse the run. The
  meter is read before a job and one job can then use a window up (the
  Claude and GPT week went from 51% to 100% used in the 2026-10-28 job, the
  five-hour window from 0% to 100% in about 15 minutes on 2026-11-01); agy
  prints the spent window as plain lines, and foreman ends the run at the
  first one with
  `agy quota spent: LINE` in the error, stops agy's process group and has
  `model_chain.py from-error` mark `agy/MODEL` unavailable until the "Resets
  in 4h45m45s" of the line; the same mark follows an agy run whose JSON
  `result` is an ERROR with that wording and an agy review that fails with
  it. A claude
  worker with Claude reviews never reads the Gemini meter. The panels are
  saved to `usage.before` and `usage.after`, Claude's first. The meter is
  the account's figure as the local `claude` reports it; the
  `claude_usage.py` caveats apply.
- Usage, from the Agent SDK's cost tracking page
  (https://code.claude.com/docs/en/agent-sdk/cost-tracking): in streaming
  input mode each turn's `result` has its own `usage` (that turn's main loop
  only), while `total_cost_usd` and `modelUsage` are running totals. So
  `tokens.json` sums `usage` over every `result`: `input_tokens`,
  `output_tokens`, `thinking_tokens` (`output_tokens_details`),
  `cache_read_tokens`, `total_tokens` = input + output, and takes
  `cost_usd` (`total_cost_usd`, a client-side list-price estimate, not what
  the subscription is charged), the model and `duration_s` (`duration_ms`:
  the SDK reference, https://code.claude.com/docs/en/agent-sdk/typescript,
  gives it no per-turn scope, so it is not summed) from the last one. The model
  recorded is the keys of the last `modelUsage` joined with `+` (what
  answered, which can differ from the alias in `--model`); the session also
  has `requested_model`, `cache_creation_tokens` and `permission_denials`.
  If the CLI died before any `result`, only input and cache tokens are known
  (from distinct assistant message ids; a message's `output_tokens` is a
  placeholder): output, thinking, total and cost are `null` in `tokens.json`,
  `unknown` in the tables and notes, and empty in the ledger columns, never
  0. Sessions are grouped into ledger rows by backend and requested model,
  in first-session order. The worker's first row has the
  `rounds`; subsequent rows have `rounds=0`. A claude review on another
  model has its own row rather than charging its spend to the worker's
  model. The claude row has
  `agent=claude-cli`, the answering model, `effort`, `tokens` including cache
  reads and cache creation, a `cache_creation_tokens` column, and in
  `notes`, after the sessions, `cost_usd=` and `requested=` (the `--model`
  value).
  `summary.md` adds a cost line.

  Claude reviews use `dontAsk`, expose and pre-approve only
  `Read,Glob,Grep,WebFetch,WebSearch`, and exclude configured MCP servers
  with `--strict-mcp-config`. Foreman supplies the diff itself. A read-only
  survey runs under the same flags (above), so a Haiku survey is answered by
  Haiku. The saved
  `~/.cache/dcfs/foreman-runs/{25.148,25.140}/review1.json` files report
  `claude-sonnet-5-5` in `modelUsage` for Haiku plan-mode reviews with
  Claude CLI 2.1.302. A probe with CLI 2.1.309 on 2026-10-24
  (`claude -p --model haiku --output-format json`, a one-word prompt) reported
  `claude-sonnet-5-5` under `--permission-mode plan` and `claude-haiku-5-5`
  under `dontAsk`. The fake CLI tests check the command and accounting, not
  the service's model selection. The CLI's `--help` documents the
  tool flags; [permissions](https://code.claude.com/docs/en/permissions)
  documents `dontAsk`. Accounting still records what the CLI reports,
  not what foreman requested.

### API backend (`api/MODEL`)

`--model api/claude-opus-5-5` runs the Claude CLI on `claude-opus-5-5`
against the Anthropic API instead of the subscription (plan step F633,
`api_route.py`). The prefix is the way in: `--backend auto` takes
`api/...` for this route (not opencode's `provider/model`), and
`--backend api` names it (what `model_chain.py foreman-args` prints for an
`api/` entry); `--backend api` with a `--model` that is not
`api/MODEL[#EFFORT]` is a usage error, exit 2. The route is on no
`model_chain` default chain.
Like other Claude launches, a `--model api/...` launch needs `--role ROLE`
or `--pin-model REASON`, unless it is a deciding review; otherwise it is
refused before starting (`foreman_test.py:ChainRoutingTest`).
`--model api/MODEL#EFFORT`, the form of a chain entry, runs at the CLI's
`--effort EFFORT`, as `max/MODEL#EFFORT` does, and the forwarder prices
MODEL; a `--effort` that names another effort is a refusal, exit 2 (F1152).

- foreman starts `api_proxy.py` for the run (loopback, ephemeral port, a
  random token) and starts the CLI with `ANTHROPIC_BASE_URL`,
  `ANTHROPIC_DEFAULT_HAIKU_MODEL=claude-haiku-5-5` (a priced model for the
  CLI's background calls) and `CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS=1` in
  its environment, never its argv. The token reaches the CLI through
  `apiKeyHelper` in `--settings` (a command that prints a 0600 file), not
  `ANTHROPIC_API_KEY`, which the run drops from the CLI's environment. The
  lane sandbox passes the names `api_route.NAMES` in, for an API run only. The
  key stays in `~/.config/dcfs/anthropic.key`, which only the forwarder reads.
- Betas: with the variable set the CLI sends three `anthropic-beta` tokens
  (`interleaved-thinking-2025-05-14`, `claude-code-20250219`,
  `effort-2025-11-24`), and the forwarder passes exactly those; any other
  token is refused (400, "no price for the beta ..."), as is fast mode.
  `claude-code-20250219` and `effort-2025-11-24` have no price on any page;
  three real calls (ledger $0.6267, Console drop $0.63, 2026-11-08) showed no
  premium beyond a cent.
- The run is refused (exit 2) before anything starts when the model has no
  price in `api_prices.py`, the key file is missing, the credit ledger is
  poisoned (`api_credit.py`, "Poisoned"), the credit's window is unknown
  (no hand reading, `api_credit.HAND_READ`, yet, or the time is outside the
  recorded window, or no reading in it), what is left, the Console's
  latest reading less the ledger's spend since, is at the margin
  (`api_credit.MARGIN_MICRO`), or the forwarder would not now admit the
  largest request of the model (`api_proxy.largest_reserve_micro`): it
  reserves more than a run may use (`api_credit.RUN_MAX_MICRO`), what is
  left less the reservation is under the margin, or the spend the Console
  has not confirmed leaves no room for it under
  `api_credit.UNREAD_MAX_MICRO`. The forwarder refuses a request whose
  `max_tokens` is above `api_proxy.MAX_OUTPUT_TOKENS`, with HTTP status
  400, so that no request reserves more than that largest one.
- The forwarder stops when the run ends, on an error and on SIGTERM; `stop`
  waits for each request in flight to be charged, so the run's cost is
  complete. That cost is read back from the ledger (`api_credit.run_spent`)
  and put in `tokens.json` in place of the CLI's estimate, with
  `cost_source` "Anthropic API credit ledger (api_proxy)".
- The admission entry is `api/MODEL` (`route_entry`); the pool for it is
  admission.py's. Reviews of an API run do not run on the API and the
  claude quota meter is not read for it. `--deciding-review` accepts
  `api/MODEL` when MODEL holds a deciding claude-backend entry in the
  reviewer chains (`max/MODEL`) or `api/MODEL` is one itself: the reviewer
  is the model, the route is billing (Main, 2026-11-09, F814). A chain
  entry `api/MODEL#EFFORT` is the reviewer MODEL, whatever its effort.
  The reviewer records the round with `--route api`.

### OpenCode backend

`--backend opencode` (or a `--model` that is `provider/model`, which
`--backend auto` takes to be opencode's) runs the job on the OpenCode CLI,
so a foreman run can spend the OpenCode Go plan (`opencode-go/...`) and the
free models (russ, 2026-10-24). Single, read-only and orchestrator
modes all work.

```bash
python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT_FILE \
    --model opencode-go/claude-haiku-5-5 [--review-backend opencode \
    --review-model opencode-go/kimi-k2.7-code] [--min-weekly-pct N] \
    [--deciding-review] [--reserve-cmd CMD]
```

What follows is from `opencode run --help` (opencode 2.1.2) and live probes
of 2026-10-24, whose events are recorded in `testdata/opencode_run_*.jsonl`
and `opencode_session_*.json`; the docs site was not reachable in that run.

- A turn is one `opencode run --standalone --format json --model M`, the
  prompt on stdin (a 400 KB prompt was read whole; the argument limit does
  not apply) and stdin closed after it. `--standalone` runs a private
  server, so the run takes the `OPENCODE_CONFIG_CONTENT` foreman gives it
  (the background service would not), and the CLI exits when the session
  is idle: the session ends with the turn. The events are in the turn's
  `.jsonl`, the `text` parts in its `.out`, the CLI's stderr in `.err`. A
  turn is good when a text line is `JOB-COMPLETE` (whitespace or matched
  `*`, `_` or backtick emphasis around it allowed) and the CLI exited 0;
  an `error` event fails it as `opencode error TYPE: MESSAGE`, a nonzero
  exit as `opencode exited with code N`, and a stream that ends
  with no `JOB-COMPLETE` as `opencode ended without JOB-COMPLETE`.
- Orchestrator mode: each fix round is another `opencode run --session ID`
  on the worker's session (verified: it remembered an earlier turn), with
  the findings and without the task. Reviews are one-shot runs in new
  sessions, in the lane, with the diff and the reviewer checklist in the
  prompt (`--review-backend opencode`; `--review-model` is required unless
  the worker is opencode, whose model it defaults to). Any refused call, an
  error, a nonzero exit or an empty reply fails a review, never NONE.
- Workers, fix turns and reviews get both `cwd` and `PWD` set to the lane;
  `session export` gets the same lane environment. Setting `cwd` alone leaves
  OpenCode able to take the session directory from an inherited `PWD`.
  Before accepting a turn, foreman checks the export's
  `info.location.directory` against the lane (resolving path aliases).
  That field is recorded in `testdata/opencode_session_ok.json:27-29`;
  the first event in `testdata/opencode_run_ok.jsonl` has no directory.
  The directory check is tested only against the fake opencode; no
  recorded export from a run with a wrong PWD exists yet.
  A mismatch fails the run with both paths, before another review or fix;
  an unreadable export or a missing directory also prevents success.
  This is a post-turn check, not a sandbox that stops an already-running
  worker from editing elsewhere. An already-failed turn keeps its original
  error.
- Permissions are a fixed allowlist, never `--auto`
  (`opencode_config`): everything not named is `ask`, which a run with no
  one to ask rejects; `read`, `grep`, `glob` and `list` are allowed; a
  write run may `edit` inside its lane only (F293: `edit` is
  `{"*": "allow", "/**": "deny", "../**": "deny"}`; a live probe of
  opencode 2.1.2 on 2026-10-29,
  `testdata/opencode_edit_probe_*.jsonl` (`_relative_form` ran under the
  rules above, `_absolute_form` under a deny-all
  followed by an allow of the absolute `<lane>/**`, both with `bash`
  denied and `external_directory` allowed),
  showed that a file
  inside the run's directory is matched by its path relative to it and a
  file outside by its absolute path, so an absolute `<lane>/**` allow
  refused the in-lane write; the docs say only that the last match wins;
  the rules name no lane because `run_opencode` starts opencode with `cwd`
  and `PWD` set to the lane and the session directory is checked)
  and run `bash` and has `external_directory` denied
  except for the approved read-only trees in `opencode_config`, pinned equal
  to `.opencode/opencode.jsonc` and `.claude/settings.json` by `foreman_test`
  (the edit denies of those trees are the `/**` deny now, and `foreman_test`
  checks each project edit deny is denied by it);
  a read-only run reads anywhere, as the
  go-feeder's `ro-review` agent does, and has `edit` and `bash` denied.
  `webfetch` and `websearch` are allowed in both, as `WebFetch` and
  `WebSearch` are on the claude backend (russ, 2026-10-24; F464): one table,
  `CAPABILITIES` in `foreman.py` (read, search, web, edit and shell per
  role), gives the claude tool lists and these permissions, and
  `foreman_test` fails when a role's capabilities differ between the two.
  `task`, `execute`, `question`, `skill` and `todowrite` are denied in
  both, as no capability of the table: `execute` is a JavaScript runtime
  that fetched a web page in a probe (the rest is inferred: it may run code
  outside the `bash` and `edit` rules, and the claude backend has no tool
  like it); `task` starts a subagent, which foreman gives an OpenCode run
  none of (a claude write run can start one through `Agent`, which needs
  no permission, and `CLAUDE_SUBAGENT_TOOLS` counts them); `skill` and
  `todowrite`, left at `ask`, are wrapped as `Unable to load skill ID` by
  SkillTool (see `opencode_denials`) and no foreman job needs them;
  `question` has nobody to answer it. The C++ backend keeps its own copy
  of the lists in `foreman_opencode.cc` (it already allowed the web
  tools), pinned to the Python config by
  `foreman_test`. The config also names the run's own model as
  `small_model` (the docs: "a separate model for lightweight tasks like
  title generation"), allows only the run's provider with
  `enabled_providers`, and sets `disabled_providers` to the refused
  providers, so a call opencode makes itself (titling a session) cannot
  reach one. The schema marks all three deprecated and names no
  replacement, so the three stand together and the answering model is
  checked again. Every opencode call (`run` and `session export`) gets an
  environment with `OPENCODE_CONFIG` and `OPENCODE_CONFIG_DIR` removed and
  `OPENCODE_DISABLE_PROJECT_CONFIG=1`, so no file changes the permissions
  or the providers (https://opencode.ai/docs/config/ and
  https://opencode.ai/docs/cli/). `--title` is not passed: the docs say
  only that it sets the session title, not that no titling model runs.
  Claude's shared project settings keep the Bash guard hook and grant only
  `Read` for those trees, with `Edit` denied. Per the
  [settings docs](https://code.claude.com/docs/en/settings#settings-files-and-who-they-affect)
  and [permission docs](https://code.claude.com/docs/en/permissions#read-and-edit),
  `~/` anchors at home; absolute rules require `//`, not `/` (which anchors
  at the settings source). `Edit` covers all built-in file-editing tools.
  [Deny wins over ask and allow](https://code.claude.com/docs/en/permissions#permission-system),
  regardless of specificity. Explicit read rules avoid
  [`additionalDirectories`](https://code.claude.com/docs/en/permissions#working-directories),
  whose edit access follows the session mode, including `acceptEdits`.
  [Subagents inherit the parent's permission rules](https://code.claude.com/docs/en/sub-agents#built-in-subagents).
  Project allow rules require workspace trust. These are tool permissions,
  not an OS-level read-only sandbox: arbitrary shell subprocesses can still
  write those trees, as the permission docs warn.
- Models of the `anthropic`, `google`, `cloudflare-ai-gateway` and
  `cloudflare-workers-ai` providers are refused (exit 2, nothing started):
  the first two are the paid API accounts, empty until 2026-11-07; the
  gateway spends russ's prepaid money; Workers AI is a free pool of 10,000
  neurons a day that only `cf_daily.sh` spends, and foreman has no neuron
  meter. So is a name that is not `provider/model` as
  `model_chain.MODEL_SPEC` has it (no space, no empty segment; surrounding
  whitespace is stripped), and the provider is compared in lower case. The
  model that answered is checked again from the session export (`info.model`
  and each assistant message's `model`): a run, fix turn or review that a
  refused provider answered fails. Other `opencode/...`
  models are not refused, so one of those that is not free bills the Zen
  balance: name `opencode-go/...` or a free model.
- Quota: for an `opencode-go/*` model (the worker's, or a review's) foreman
  reads the Go windows with `opencode_go.py` before and after the run, and
  writes them to `usage.before` and `usage.after`. It refuses (exit 2,
  nothing started) when the five-hour or the week window is used up, when
  100 minus the week's percent used is under `--min-weekly-pct`, or when
  the meter cannot be read. 0 skips the meter. Free and local models have
  no meter.
- ChatGPT Plus guard (follow-up F201), for an `openai/*` model (Sol on
  ChatGPT Plus, 5-hour and weekly windows; "The usage limit has been reached"
  names no reset). Before and after the run foreman reads the Plus windows
  with `codex_meter.py` (`GET /backend-api/wham/usage`; the sources are in the
  `codex_meter` section) and writes them to `usage.before` and `usage.after`.
  It refuses, exit 4 (a deferred launch; 2 with `--no-defer`) with nothing
  started, when the five-hour window is used up or the week is used up or has
  less than `--min-weekly-pct` left; when the meter cannot be read it refuses
  with exit 2 (the reason is said: no credential, an expired token, an HTTP
  status; never the token or account id). `--min-weekly-pct 0`
  skips the meter. The refusal names the window that is spent and its reset
  (`openai five-hour window used up, resets TIME; not starting.`) and marks the
  `openai` pool unavailable until that reset through `model_chain.py`, so the
  chain falls through; an unreadable meter marks nothing, since no reset is
  known. The meter is read at the moment of use and never cached.
  `model_chain.py pick` skips an `openai/*` entry the same way, and
  `from-error` on "usage limit has been reached" marks `openai` until the
  meter's reset (five hours when it cannot be read, as for Go). For a job that
  wants the reset time (F194's resume on quota), `codex_meter.py --reset`
  (run as `python3 -I`) prints it, `2026-10-31T18:24:24Z`, the later reset
  of the windows that are used up; exit 1 if none is, or the meter cannot be
  read. It is the one rule `from-error` and the gates use
  (`codex_meter.limit_reset`).
- The Go reserve and the job cap (plan step 25.128), for an `opencode-go/*`
  model. A pool that resets unspent is lost, but the Go plan keeps points
  for reviews until its reset (`cost_model.py reserve`, above):
  `opencode-go/deepseek-v4-pro` and `opencode-go/kimi-k3` are entries of
  the `[dcfs-reviewer]` chain (`config/model_chains.toml`), the first its
  first entry and its only one of tier 0. Whether that still gives the
  reserve a reason, now that `docs/rules/process/one-review-bar.md` refuses
  their MERGE as a deciding round, is row F1186. Before the run foreman
  refuses, with exit 4 (a deferred launch; 2 with `--no-defer`), nothing
  started and the pool marked for `model_chain.py`, so that the chain falls
  through instead of the run failing:
  - a third job: when two other foreman processes with an `opencode-go/*`
    `--model` or `--review-model` are running, counted from `/proc` (not the
    dashboard's `running.json`, which lists Claude subagents). The cap holds
    for any job, and with `--min-weekly-pct 0`; it is checked first, and
    marks each Go model asked for until `+15m`, OpenCode's own longest retry
    delay, since nothing says when a running job ends;
  - a job that would dip into the reserve: remaining points less the job's
    expected cost (the mean of the pool's measured jobs, else the default at
    `cost_reserve.py`) under the reserve. It marks `opencode-go` with
    `--non-deciding-only` until the reserve frees the job
    (`cost_reserve.free_at`), at the latest the reset;
  - any job, when the pool is used up or the five-hour window is at 95% or
    more: it marks `opencode-go` until the pool's or the window's reset.
  `--deciding-review` (read-only jobs only) says the job is a deciding
  review: the reserve does not refuse it, and its ledger note starts
  `foreman mode=read-only; deciding-review;` so that `cost_model.py` counts
  the row as a review, not a survey, and measures the points per review from
  it. The reserve is read by `--reserve-cmd` (default `cost_model.py` beside
  `foreman.py`) as `reserve 'OpenCode Go week' --json --root MAIN_REPO`, which
  reads the meter again; exit 0, 10 and 11 are the gate's states and carry the
  JSON. A reserve that cannot be read (any other exit, or output that is not
  JSON) refuses a job that is not a deciding review, with nothing marked; a
  deciding review goes on and says so. `--min-weekly-pct 0` skips the reserve
  and the meter.
- `--deciding-review` is refused, exit 2 with nothing started or changed and
  the reason on stderr, unless the resolved backend and `--model` are a
  deciding entry (`models`) of the `dcfs-reviewer`, `dcfs-style-reviewer` or
  `dcfs-rules-reviewer` chain in the chain file (`$DCFS_MODEL_CHAINS`, else
  `~/.config/dcfs/model_chains.toml`, parsed by `model_chain.py`'s
  `load_chains`). A `non_deciding` entry, a model in no chain, a chain file
  that cannot be read and a missing `--model` are refused alike: under
  `--deciding-review` the refusal names the deciding entries. The effort
  (`#EFFORT` of a `max/` entry) is not compared.
- A failed run's error text (the `error` event's message, with its
  `retryAfterMs`, else the CLI's stderr) is passed to
  `model_chain.py from-error --model M`, so a "Free usage limit reached" or
  a rate limit marks the model unavailable for the chain; its answer goes
  to stderr. The run is over: foreman does not retry or try another model.
  `--model-chain-cmd` replaces the command (default: `model_chain.py`
  beside `foreman.py`).
- Tokens are from `opencode session export --standalone SESSION`, the
  assistant messages summed: the session's `info.tokens` also counts the
  title call, and the events' `step_finish` can be missing for the last
  step. `output_tokens` includes reasoning, which opencode counts apart.
  A session is exported whole, so a fix turn is the difference from the
  turn before. An export that cannot be read, has no assistant message or
  has a message without every token figure (null is not zero) leaves the
  counts and the cost unknown (empty in the ledger), never partial; so does
  a review that fails before it runs and a turn that dies before it names
  a session. A message with no cost leaves only the cost unknown. `cost`
  is opencode's own figure for the call, not what the plan charges.
- The ledger row has `agent=opencode`, the model that answered
  (`provider/model`, with `#variant` when it is not the default), the
  cache-write count in `cache_creation_tokens` and `requested=` in `notes`,
  as the claude rows do. `--effort` and `--compact-above` are claude's;
  put a variant in the model name (`provider/model#high`).

### Containment of a run (F293)

A worker changes its lane only (the first item of the moratorium exit, F297).
The main checkout is `<main>` when the lane is `<main>/lanes/lane-N`; a lane
elsewhere has none, and none of the three checks below runs for it.

- **Edit permission (OpenCode write runs)**: see "OpenCode backend". It is a
  first line only: `edit` does not constrain `bash` (`sed -i`, a redirect),
  and the claude and agy backends have no such rule at all.
- **Brief refusal** (write runs, every backend; exit 2, nothing changed): a
  brief that contains an absolute path (or `~/...`) that resolves strictly
  below `<main>`, and not under `<main>/lanes/` (so not the worker's own
  lane or its `.review`, nor another lane) and not under an approved
  read-only tree, is refused. The brief's verb is not read, so naming a
  main-checkout file to read refuses too: say "the lane has it". `<main>`
  itself, a relative path such as `docs/plan/x.md` (it is the lane's) and a
  read-only run are not refused.
- **Main-checkout-clean check** (every run, read-only too, every backend):
  `git -C <main> status --porcelain` must list nothing before the run, or
  the run is refused (exit 2, with the listing), and nothing after it, or
  the run fails with the files named in `summary.md` and the ledger row. A
  git that cannot run, or fails, is a failure, never "clean". No file is
  left out: foreman appends its ledger row to the dashboard directory, not
  to the main checkout. Consequences: a run is refused while the
  orchestrator has uncommitted work in the main checkout, and a run fails if
  the orchestrator changes the main checkout while it goes.

### The lane sandbox (`--lane-sandbox`, on by default)

On by default since the rollout flipped it, in its own commit
(`docs/plan/notes/lane-containment-deploy-2026-10-31.md`, sections 8 and
10); `--lane-sandbox off` turns it off, loudly. With the sandbox on and the
launcher, every worker, fix and review CLI of the run is started by
`start_child` through `lane_sandbox_launcher` (see that section): the lane
writable, the main checkout (its `.git` and the other lanes with it)
read-only, a private `/tmp` and PID namespace. The F293 checks above stay,
as the alarm for a sandbox defect.

The launcher is `--lane-sandbox-launcher PATH`, else
`$DCFS_LANE_SANDBOX_LAUNCHER`, else
`~/.local/libexec/dcfs/lane_sandbox_launcher` (`resolve_lane_sandbox_launcher`),
and its bubblewrap is the `bwrap` beside it, which foreman passes as `--bwrap`.
Install the two there, once and after every change to the launcher, with

```sh
bazel run //tools/agents:install_lane_sandbox
```

which copies the statically linked launcher and the pinned Alpine
bubblewrap-static out of the output base (`install_lane_sandbox.py`). The
directory is below HOME, which the launcher hides, and no sandbox binds it, so
no worker can write them directly (a deliberate worker can still reach
the host through the lane's git config and the user-level CLI config:
F456, F457, F458). foreman builds and installs nothing: a
launcher not installed is a usage error, exit 2, that names the install step.
A launcher or bubblewrap that lies, as named or where a link leads, where some
lane sandbox can write is refused the same way (deploy note, item 15: a worker
could leave a stub there that runs every later run unwrapped): every lane (so a
lane's `bazel-bin` link), the shared Bazel output base and disk cache (so any
`bazel-bin`), the gate slots, the CLIs' directories below, the dashboard,
foreman's runs and the run's `--out` (`lane_sandbox_writable_roots`). A run
cannot be recorded as wrapped by a stub a worker left there. The run's lane may
not be, or hold, the main checkout (deploy note, item 14): the lane's writable
bind would cover main's read-only one; `lane_sandbox_flags` refuses it, and the
launcher refuses a lane that is or holds any `ro_dirs` directory.

foreman binds, when present:

| Bind | Mode | Why |
|---|---|---|
| `<main>` (or `$DCFS_MAIN_REPO`) | read-only | reads of main; writes fail with `EROFS` |
| the approved read trees (`~/Sources/linux` and the rest) | read-only | the worker preamble's list |
| `~/.local/bin`, `~/.local/share/claude`, `~/.npm-packages`, `~/.config/opencode`, `~/.cache/dcfs/foreman-prompts` | read-only | the CLIs' programs, opencode's global config, the briefs a worker is told to read |
| `~/.claude`, `~/.cache/claude-cli-nodejs`, `~/.local/state/claude`, `~/.gemini`, `~/.local/share/opencode`, `~/.local/state/opencode`, `~/.cache/opencode` | read-write | what each CLI writes |
| `~/.claude.json` | read-only (a file) | claude renames a temporary file over it, which a bind cannot take; the write is lost, the turn goes on |
| `~/.gitconfig`, `~/.gitconfig.local`, `~/.gitignore.global` | read-only (files) | git's identity and excludes; without them a commit inside has the identity git guesses from the host's name |
| the run's `--out` and the dashboard directory | read-write | logs, summary, ledger |
| `/run` | an empty tmpfs, with `/run/systemd/resolve/stub-resolv.conf` bound back read-only | the host's control sockets (Docker, the D-Bus buses, systemd, snapd, lxd, the screen session, gpg-agent) live there, and a socket file on a read-only bind still connects: a mistaken `docker` or `systemctl` would act on the host (F663, `docs/plan/notes/trust-threat-model-2026-11-07.md`, H3). `/var/run` links to `/run`; the stub file is what `/etc/resolv.conf` links to (`lane_sandbox.cc:AppendHostRun`, `lane_sandbox_guest_test.cc:TheHostsControlSocketsAreNotReachable`). Abstract-namespace sockets belong to the shared network namespace and stay reachable. Nothing sandboxed uses Docker today (`act` runs from Main's session), so no role gets the socket back |
| `/dev/kvm` (`--devices`), when the host has it | read-write (a device node) | a QEMU guest test needs KVM (`docs/rules/process/bazel-kvm.md`); the launcher binds no device unless it is listed, and a missing one is refused, so a host without KVM lists none. It makes no path writable: the launcher binds only a character device below `/dev`, with the strict `--dev-bind` after bubblewrap's own `--dev /dev` (`lane_sandbox.cc:ResolveDevice`, `BuildBwrapArgv`), and the guest test gets `EROFS` for main under foreman's flags, `--devices=/dev/kvm` among them (`lane_sandbox_guest_test.cc:ForemansFlagsMakeMainReadOnlyAndTheLaneWritable`). The model checks that a guest run is possible and writes nothing; whether the bind widens a path is outside the model (`Write` ignores `mnt.devs`) and is shown by the launcher and the guest test (`formal/lane_containment.tla`, `WorkerGuestPossible`; the bug `no_worker_kvm` is a caller that lists none) |

Not bound: `~/.cache/dcfs` as a whole. It holds the merge spool
(`~/.cache/dcfs/merge-spool`, whose `answers/` and `work/` only the runner may
write), foreman's coordinator sessions, the pool marks and the other runs'
output, none of it a worker's to write (deploy note, item 7); the HOME tmpfs
hides it: with foreman's own flags, a payload that makes `answers/` (or
`work/`) and writes a forged record there writes only into that tmpfs, and the
host's spool never has the file (`lane_sandbox_guest_test`,
`ForemansFlagsMakeMainReadOnlyAndTheLaneWritable`). `lane_sandbox_flags` also
refuses (ValueError, the run does not start) a writable directory that is,
holds or lies in the spool, or that is, holds or lies in the main checkout
without lying in the lane (an `--out` or `$DCFS_FOREMAN_DIR` in main or in
another lane would be writable over the read-only bind; deploy note, item 8),
and the launcher refuses the same for any `rw_dirs`.

The binds are the same for every backend. The environment inside is an
allow-list (PATH, the locale, TERM, USER and the like, `DCFS_*`, `OPENCODE_*`,
and TMPDIR when it is in the lane): a passed value is in bubblewrap's argv,
which every local user may read, so no secret is passed. Over it go the
agents' shell variables (`AGENT_SHELL_ENVIRONMENT`: `SHELL=/bin/bash` so far).
The launcher reads flags from a file too: `--flagfile=FILE`, one flag per line
(abseil's own). A launcher that refuses (exit 125, the reason on the CLI's
stderr) fails the session; nothing runs unwrapped. A run inside a sandbox
(`DCFS_IN_LANE_SANDBOX=1`, which the launcher sets; another value is the host's,
and wrapped) is not wrapped again, but the mark is believed only with proof: the
main checkout must be a read-only mount (`statvfs` `ST_RDONLY`,
`mount_is_read_only`), or the run is refused, exit 2 (deploy note, item 9: a
host shell can export the variable). It is also refused when it cannot write its
lane, since every lane but the sandbox's own is read-only there, and, in
orchestrator mode with the history check, because that needs `<lane>.gate`
beside the lane in the read-only `lanes/` (deploy note, item 9; use `--single`,
`--read-only` or `--no-history-check`).

`--lane-sandbox off` is not a silent fallback (the note's section 10 and item
12): the run prints a notice that its CLIs are not in the sandbox and what still
guards main, and its ledger rows' notes say `unwrapped`. `--detach` inside a
sandbox is refused, exit 2: the detached run would end with the sandbox's PID
namespace, so a worker runs its sub-runs attached.

**Exemptions.** Three functions run an agent CLI through `subprocess.run`, not
`start_child`, and so outside the sandbox on purpose
(`LANE_SANDBOX_UNWRAPPED_QUERIES`): `read_usage` (`agy -p /usage`),
`read_claude_usage` (`claude_usage.py`, claude's `/usage` panel) and
`read_opencode_export` (`opencode session export`). They read a meter or a
finished session, run no model turn and edit no file of the lane. The test
`LaneSandboxTest.test_the_agent_clis_outside_the_wrap_are_the_listed_exemptions`
scans the source and fails on any other agent CLI run that way.

**A wrapped stop is a hard kill.** A stop of foreman sends SIGTERM to the
child's process group (`stop_running_children`); under the sandbox the child
is the launcher, which became bubblewrap's monitor, and the payload runs in
the namespace below it, so the CLI never sees SIGTERM: it is killed when the
monitor dies (`--die-with-parent`, the PID namespace's init). A CLI that
flushes its transcript on SIGTERM loses that flush. Measured:
`lane_sandbox_guest_test`'s `SigtermOfTheLauncherIsAHardKillThePayloadNeverHears`
(the launcher dies of SIGTERM, the payload's handler does not run, every
process below it is gone) and, as its control, the payload given SIGTERM
itself runs its handler. Forwarding the signal would need an init of our own in
the namespace; not built. The consequence for a resume: `foreman.py` never
resumes a worker session after a stop (a rerun starts a new CLI session, on the
branch's commits with `--continue-branch`); `--resume` is used only by
`foreman_session.py`'s coordinator turns (`claude_command(resume=...)`), which
are not wrapped yet.

Not wrapped yet: `foreman_session.py`'s turns. A detached run does not outlive
the sandbox it started in (the PID namespace ends with the payload), so a
wrapped turn would kill every `--detach` run it started; the note's section 8,
"Risks: findings", item 5.

### Compaction

`--compact-above PERCENT` (claude worker; default 20; `--no-compact` turns it
off) keeps a session's context from growing, in two ways, because the two
modes differ in whether a session has a pause point.

**Orchestrator mode.** The worker session is held open across the review
rounds, so it has pause points: after the worker's turn and before each fix
round. There foreman sends `/context` as a user message and parses the
`**Tokens:**` line of the answer, such as `25.5k / 1m (3%)` (used and window;
the CLI's estimate). When used is over PERCENT of the window it sends
`/compact` and records the `compact_boundary` event's `pre_tokens` and
`post_tokens`.

**`--single` and `--read-only`.** A single session has one user turn and no
review rounds: foreman sends the prompt once, and the turn ends with
`JOB-COMPLETE`, when stdin is closed and the CLI exits. So its only pause
point is the end of the run, where compacting helps nothing, and a session
that runs one long turn has none before it. foreman sends no `/context` or
`/compact` to it and runs no timer to make a pause (a timer is what the rules
forbid). What the CLI offers inside a turn is its own auto-compaction, and
the window it compacts at can be set: `claude --autocompact TOKENS` (the CLI
reference, https://code.claude.com/docs/en/cli-reference.md, "requires Claude
Code v2.1.221 or later", below the 2.1.259 that foreman needs anyway). So
foreman starts a single claude session with `--autocompact` at PERCENT of 1M
tokens (`auto_compact_window`; 20 is 200000), and the CLI compacts inside the
turn when the context reaches that. The window is taken as 1M because Sonnet 5
and later, Haiku 5.5, Opus 4.7 and later and the Fable models run with it by
default (https://code.claude.com/docs/en/model-config.md, "Extended
context"), and a single session cannot ask `/context` before its only turn.
The constant holds only for those models: for a 200K model, 20 percent of 1M
is 200000, which the CLI caps at the window, so it compacts no earlier than
its default. The accepted range is 100K to 1M ("Set the auto-compact
window"), so foreman raises a smaller PERCENT to 100000 (the value of 10).
The variable `CLAUDE_CODE_AUTO_COMPACT_WINDOW`, when the caller's
environment sets it, takes precedence over the flag (the same page).

What is known of the flag in `claude -p` stream-json mode: it is documented for
the CLI, and `claude --help` on this machine lists it
(`--autocompact <auto|tokens>`, "Auto-compact window size (auto, or 100k–1M
tokens)"). That it takes effect in `-p` mode is not documented and was not
observed: no recorded run was started with the flag, and the one auto
compaction cited below (967k) was at the CLI default, so none shows a
`compact_boundary` event with `trigger` `auto` at a foreman-set window. A
run started with the flag, past the window, would show it in its
`worker.jsonl`; foreman does not add it to `tokens.json`.

- Why a percent of the window for orchestrator mode: `/context` reports the
  window of the model that answered (200k or 1m), so one number fits every
  `--model`.
- Both commands work as user messages in `claude -p` stream-json mode
  (probe 25.87). Each answers with a fresh `system/init`, a synthetic
  assistant turn and a `result` with `local_command` (`context` or
  `compact`); `/compact` also emits `status` `compacting`, `compact_boundary`,
  a summary `user` turn and a `Compacted` stdout line. These events go to
  `pause<N>.jsonl` and are not sessions: `tokens.json` counts sessions from
  `worker`, `fix<N>` and `review<N>` only, and the requested model is the
  first `init`.
- `tokens.json` has a `context` list, one entry per pause point: `at`
  (`after-worker`, `before-fix1`), `used_tokens`, `window_tokens`,
  `compacted`, and `pre_tokens`/`post_tokens` when it compacted. `summary.md`
  has the same as a "context" table. A single run has no entries.
- An answer foreman cannot read, or a `/compact` that fails (an `is_error`
  result, or no `compact_boundary`), is recorded as `error`, reported on
  stderr, and the run goes on with the context as it was. A CLI that dies
  while answering fails the run (`claude exited during /context (code N)`).
- A compaction's cost is in the running `total_cost_usd`, so it lands in the
  cost of the next turn; its tokens are not in any `usage` (the result of a
  local command has zeros).
- agy has no compaction here; its probe is separate.

#### How the default of 20 was chosen

What the docs say. Claude Code compacts by itself when the context reaches the
auto-compact window, which for a model with the 1M window is about 967k tokens
unless set lower (model-config.md, "Default auto-compact thresholds").
Compacting costs a request that reads the whole conversation: with a warm cache
it reads that prefix from the cache at a fraction of its size, and with a cold
one at the full input price (prompt-caching page, "Compacting the
conversation"). The page advises compacting "at a natural break in your work"
instead of "waiting for auto-compaction to trigger mid-task". The `--single`
compaction is that mid-task auto-compaction, which the page advises against; it
is still chosen because a long single turn otherwise grows to the CLI's default
window and every later request of the turn pays for that context. Claude Code's
own idle compaction (a long conversation compacted shortly before its cache
expires) applies at a context size of `CLAUDE_CODE_IDLE_COMPACT_MIN_TOKENS`,
whose default is 200000 and floor 100000 (the env-vars page). The docs name no
threshold for a headless run, so the default is that number: 200000 is 20
percent of the 1M window.

What the recorded runs show (`~/.cache/dcfs/foreman-runs/*/tokens.json`,
`context` entries, read on 2026-10-24; every window was 1000000):

| readings | n | min | median | 90th | max | over 200k |
|---|---|---|---|---|---|---|
| `after-worker` | 49 | 49,900 | 181,600 | 323,800 | 488,700 | 18 |
| every pause point | 117 | 49,900 | 193,400 | 338,700 | 514,200 | 49 |

A worker turn ends, in the median run, just under the default, and in 18 of
49 runs over it, so the default compacts a little over a third of the steps
before their fix rounds and leaves the small ones whole. From the stream of each
claude `worker.jsonl` there (a request's context is its `input_tokens` plus
`cache_read_input_tokens` plus `cache_creation_input_tokens`), 36 of 94
sessions had a request over 200k, the largest `sub-orchestrator-1`, at
965,870 with 833 requests that read 373 million input tokens in all, the
only one that compacted (`trigger` `auto`, `pre_tokens` 967051, `post_tokens`
14694), at the CLI's 967k as documented. The 43 million that 25.108 was
opened for is `sub-orchestrator-2.run1`: 231 requests, 43,236,366 tokens,
largest request 314,153. A single run past 200k should compact there, by the
CLI, instead of rereading the transcript to the end, if the flag applies in
`-p` mode (not observed).

The trade-off is that a summary replaces detail the worker may need later in
the same turn. PERCENT is the knob; `--no-compact` returns the CLI's default.
No figure above says how much a given step loses, so none is claimed.

### History check

In orchestrator mode, on both backends, foreman itself checks the branch's
commits, because the review rounds judge code and not history: in 25.83 S2 a
run of a worker, two review rounds and two fix rounds still could not merge,
since its first commit mixed tests and code and three subjects were 84 to 110
columns, which only the merge check saw. After the worker's turn and after
each fix round, foreman runs the checks of main, not of the branch (F218: a
branch that changes a checker must not be judged by its own change). It
fetches main into the lane, checks out main's tip as a detached worktree at
`<lane>.gate` beside the lane, and runs from there; the Bazel disk cache is
shared, so the builds are mostly hits:

```bash
# cwd: the lane
bash LANE.gate/.github/ci/commit_subjects.sh BASE..HEAD
# cwd: LANE.gate
bazel run //tools:test_first_tool -- --workspace=LANE --first=FIRST --last=HEAD
bazel run //tools:weakens_tool -- --workspace=LANE --first=FIRST --last=HEAD
```

`BASE` is the commit the branch was made from and `FIRST` the first commit
above it (the tests-only one). The weakens check (F282) lists every deleted
test case and every changed expected value in each commit of the slice and
refuses the commit unless it carries a `Weakens:` trailer with a reason
(docs/rules/process/test-weakening.md says who judges it). A nonzero exit of any
of the checks is a finding, like a review's: its command, exit code and
output (stdout and stderr together) go into the next fix round after the
review's findings, or alone when the review said `NONE`, and the round does
not end the loop while any fails. A
history still failing after the last fix round fails the run (exit 1, with
`history check failed after the last fix round` and the failing checks in
`summary.md`). A command that cannot be started (no `bash`, no `bazel`, git
failing) fails the run at once, since no fix round could help. A branch with
no commit above `BASE` has nothing to check and is recorded as not run.

The checkout is persistent, one per lane (russ, 2026-10-31: lanes exist to
keep a warm Bazel cache, and the number of gate checkouts is bounded by the
number of lanes). A run makes `LANE.gate` when it is not there and moves it to
main's tip with `git checkout --force --detach` on every use. Whatever the
run's outcome, it never shuts Bazel down, expunges the output base or removes
the worktree, so the next run on the lane builds on the output base the last
one left. (A release at the end of every run, with `bazel shutdown`,
`bazel clean --expunge` and `git worktree remove`, was built on 2026-10-31 to
free the inodes of the output bases, and reverted the same day.) Two runs on
one lane share the checkout, and each moves it to main's tip before it checks.
A gate directory deleted by hand is made again (`git worktree prune` first).
Reclaiming a gate is the maintainer's: `bazel shutdown` and
`bazel clean --expunge` in it through the gate, then
`git worktree remove --force`.

- `summary.md` has a `## history check` section with one line per check
  point (`after worker`, `after fix1`, ...) giving each check's verdict, `ok`
  or `FAILED (exit N)`, and each check's output is in `history<N>.out` beside
  it (N counts the check points). With `--no-history-check` the section says
  `off`.
- Single and read-only runs never check. `--no-history-check` is for
  orchestrator-mode jobs that are not plan steps (their commits need no step
  prefix or test-first order).
- The commands run in the foreground, with no timeout: `bazel run` needs the
  maintainer's Bazel (and, for the test-first check, `/dev/kvm`), which is how
  the foreman's own tests are run too. Foreman's tests use a fake for both
  commands.

### Execution and protocol

1. Checks out a fresh branch in `LANE` tracking `FETCH_HEAD` of the main
   repository (`$DCFS_MAIN_REPO` or `~/Sources/dircachefs`), and records `base`.
   With `--read-only` it skips this step: no git command runs.
2. Measures quota before the run via `agy -p /usage` filtering for Gemini
   models (and, for claude sessions, `claude_usage.py`; see "Claude
   backend").
3. Runs the worker session in `stream-json` mode:
   - Starts `agy` with `--input-format stream-json --output-format stream-json`
     and `-p=`.
   - Sends the worker prompt with an instruction appended to print
     `JOB-COMPLETE` when all work, including background commands, has finished
     and reported.
   - Keeps stdin open, reads stdout NDJSON events line by line, writes them to
     `worker.jsonl`, and streams agent response text to `worker.out`.
   - Closes stdin when an `agent_response` contains `JOB-COMPLETE`, then waits
     for `agy` to emit the final `result` event and exit.
   - If `agy` exits early (crash, quota, or an `ERROR` result), records the
     failure in `summary.md` and terminates the job immediately.
4. Up to two review/fix rounds:
   - Read-only review: runs `agy -p ... --mode plan --output-format json`
     inspecting `git diff base HEAD` and uncommitted files against style and
     agent rules. The review text goes to `review<round>.out` and agy's raw
     JSON object (with `usage`) to `review<round>.json`.
   - If review outputs `NONE`, the step is clean and the loop breaks.
   - If review outputs `NONE` but the history check (below) failed, the loop
     goes on to a fix round all the same.
   - Otherwise, runs a fix round in `stream-json` mode with the review
     findings (and the failed history checks' output), saving events to
     `fix<round>.jsonl` and text to `fix<round>.out`.
     On the claude backend the fix round is a new turn of the worker's own
     session, not a new process.
5. Measures quota after the run, and writes `summary.md` reporting the branch,
   base commit, commits made, uncommitted changes, last review, the history
   check's verdicts, quota delta and a token table (role, model, the five
   counts).
6. Writes `tokens.json` and adds one dispatch-ledger row (below).

### Token counts

Every agy session (worker, each fix, each review) is recorded as one entry of
`tokens.json` in `--out`: `role` (`worker`, `fix`, `review`, `single`), `name`
(`worker`, `fix1`, `review1`), `model`, `usage` (`input_tokens`,
`output_tokens`, `thinking_tokens`, `cache_read_tokens`, `total_tokens`),
`subagent_calls` and `duration_s`; plus `total`, and `coordinator` when the
run was launched for one (`run_coordinator`: `DCFS_COORDINATOR`, else the
roster name of the `DCFS_DISPATCHER_STATE` session; admission prices a job
from it). `thinking_tokens` is part of
`output_tokens`, not added to it. Stream sessions take the
counts from the `result` event's `usage` (the sum of the `step_update` usage
fields if agy died before a result), review sessions from the JSON object's
`usage`. The model is `init.model` for stream sessions and `--review-model`
for reviews (the JSON object has no model). A failed run records the sessions
that ran.

Subagents inside a Gemini session are not attributed separately. Found in the
12 worker and fix recordings of 2026-10-17/18: `init.tools` lists
`invoke_subagent`, `define_subagent`, `browser_subagent` and
`manage_subagents`, but no `step_update` has a `tool_name` of
`invoke_subagent` or `browser_subagent`, every event carries the one
`conversation_id`, and `result.usage` equals the sum of the `step_update.usage`
fields exactly. So `result.usage` is the session total and would include any
subagent steps that appeared as ordinary steps; `subagent_calls` counts such
tool calls so a session that used subagents is visible. If a subagent ever
shows as events with another `conversation_id`, attribute it then.

The ledger row (`dashboard_lanes.py ledger add`, run by foreman against
`$DCFS_DASHBOARD_DIR`) has `agent=agy`, the worker model, `tokens` the
`total_tokens + cache_read_tokens` sum (as the Claude rows count their
tokens), `duration_s` the summed session durations, the `input_tokens`,
`output_tokens` and `cache_read_tokens` sums, `rounds` the review rounds run,
and in `notes` `foreman mode=orchestrator;` (`single`, `read-only`) then each
session as `name=total_tokens` (`; failed` when the run failed). Thinking
tokens have no ledger column: they are in `tokens.json`.

Known issue (2026-10-18): foreman hung on a non-JSON `AGY_ERROR` line, such as
agy's 429 `RESOURCE_EXHAUSTED` ("undecodable agy event"), and could leave the
lane mid-rebase. On 2026-10-19 (25.54) a 429 was reported as an error and
foreman exited 1 instead. On 2026-11-01 agy's plain quota lines ("error:
Individual quota reached ...") still left a run waiting on its stdin; foreman
now ends the run at the first such line (`agy quota spent: LINE`), stops
agy's process group and has `model_chain.py from-error` mark the model. After
any foreman failure, check the lane (`git status`) and abort any rebase.

The tests are `//tools/agents:foreman_test`.

## review_findings

Maintains the review findings ledger and provides summary counts across review
sessions. The ledger is one file per review (F854):
`docs/plan/review-findings/<step>/<role>-<round>.tsv`, where `<role>` is the
reviewer column up to its first `/` and `<round>` the round; the rows have the
ledger's eleven columns and no header. Two reviewers of one role in one round
get a suffix (`dcfs-reviewer-1-SUFFIX.tsv`): `migrate` gave the old rows the
reviewer field after the role (model and effort), slugged (two that slug alike
get `-x` after it), and `add --suffix SUFFIX` takes a name that starts with a
letter or digit, then `[A-Za-z0-9._-]`, and refuses any other. `add` writes the
review's file in the checkout it runs in (the step's lane; commit it on the
step's branch), once: a review already recorded is an error, and the next round
is the next file. It refuses the main checkout, so no tool dirties it
(`merge_lane` needs a clean main). `add`, `summary` and `checks-owed` each take
`--repo DIR`; without it `summary` and `checks-owed` read the main checkout's
ledger. A row in a file that is not its (step, role, round), or with another
field count, is an error that names the file. `land` refuses a branch that
deletes a review file of `origin/main` and one that brings back the single
`review-findings.tsv`, and says how a branch from before the split moves onto
main: `git rm` the old file where the rebase stops, then `add` its own new rows.
`migrate` split that file into the reviews once (F854); it refuses where the
reviews directory is in use.

Usage:

```bash
# Add a findings block from stdin
python3 -I tools/agents/review_findings.py add --step S --round R --reviewer X --date D < block

# Print summary counts by category, rule, severity, and mechanizable
python3 -I tools/agents/review_findings.py summary

# List the step, file and summary of every row with mechanizable=could
python3 -I tools/agents/review_findings.py checks-owed

# Split the single review-findings.tsv into one file per review
python3 -I tools/agents/review_findings.py migrate
```

Or via Bazel:

```bash
bazel run //tools/agents:review_findings -- add --step S --round R --reviewer X --date D < block
bazel run //tools/agents:review_findings -- summary
bazel run //tools/agents:review_findings -- checks-owed
```

`checks-owed` prints a `step`, `file`, `summary` table, tab-separated, for the
clerk to turn into entries of the mechanizable-checks list. A row whose
`mechanizable` cell mentions `could` without being exactly `could` (a
hand-written `mechanizable: could`) is not listed; one stderr line names it
and its line number, so the clerk can correct the cell.

The findings block format has one finding per line (or wrapped, below),
separated by ` | `:
```text
severity | category | rule | file | summary | mechanizable | outcome
```

`add` reads it with the F847 grammar: the severity in any
case, after a list marker (`- `, `1. `, `* `) if there is one, and a finding
wrapped over indented lines as one line until it has its seven fields. Fields
split at ` | `; a bare `|` stays in its field only if that gives seven fields
and none is empty. Otherwise every `|` is a split, so `| |` is an empty field
and a bare `|` elsewhere on that line splits too. An indented line after a
complete finding is an error.

- `severity`: `blocker` (a finding), `remark` (a remark, F903), `none`
  ('none' records a review that found nothing); `should` and `nit`, the
  grades before F875, appear only on older rows; add refuses them. A
  remark's row leaves the `rule` field empty; add refuses one that names a
  rule.
- `category`: `correctness`, `test-gap`, `model-gap`, `dead-code`,
  `comment-accuracy`, `contract-claim`, `status-handling`, `naming`,
  `test-shape`, `commit-hygiene`, `docs`, `style-other`.
- `rule`: the rule the finding breaks (a `docs/style.md` section or rule
  file), or empty; a remark's row leaves it empty.
- `file`: `path:line` or empty.
- `summary`: one line, no tabs.
- `mechanizable`: `checked`, `could`, `no`.
- `outcome`: `fixed <commit>`, `declined`, `question`, `open`; a remark's
  row is recorded as `noted`, and `add` refuses a remark row with any other
  outcome and a finding's row recorded as `noted`.

The tests are `//tools/agents:review_findings_test`.

## harness_report

Generates a Markdown report of harness measurements from
`docs/plan/review-findings/` and the dispatch ledger in the dashboard
directory:
- First-review acceptance rate and review rounds per step (by agent type,
  by model, by brief shape and by slice size).
- Findings by category over time (per ISO week) and the share of findings
  with `mechanizable = checked`.
- Tokens per merged line (ledger tokens / numstat of the step's commits on
  main).
- The percent of each pool's weekly quota spent per merged step, for the
  Claude, Gemini, agy Claude/GPT, ChatGPT Plus and OpenCode Go weeks, and
  the weekly table the dashboard charts. It is `quota_share.py`'s conversion
  (below) over the ledger and the quota readings in `$DCFS_DASHBOARD_DIR`
  (default `~/.cache/dcfs-dashboard`: `budget.json`, `pools_history.json`,
  `quota.json`) and foreman's `usage.before` and `usage.after` under
  `~/.cache/dcfs/foreman-runs`. A merged step is one the ledger marks merged
  or that has a commit on the current branch whose subject starts with its
  number. A week or pool with no reading is `unmeasured`, never 0. What can
  be measured: the Claude week (every reading is in `budget.json`) and the
  agy pools (from the panels foreman saved) and the ChatGPT Plus week (from
  `quota.json` and the one-week `pools_history.json`); not yet Go, whose
  ledger rows carry no cost and none names an `opencode-go/` model so far,
  and whose readings the dashboard keeps for one week only. Go's week would
  be shared by tokens across models of different price.
- Data quality section counting malformed rows and missing fields.

Usage:

```bash
python3 -I tools/agents/harness_report.py [--root DIR] [--out FILE]
```

Or via Bazel:

```bash
bazel run //tools/agents:harness_report -- [--out FILE]
```

The repository root comes from `$BUILD_WORKSPACE_DIRECTORY`, else
`$DCFS_MAIN_REPO`, else the current directory's git root, with `--root DIR`
to override.

The tests are `//tools/agents:harness_report_test`.

## quota_share

The one conversion from a pool's weekly meter to a step's share of it
(`tools/agents/quota_share.py`, no file read): the meter's peak reading of a
week is shared among the tokens the ledger logged in that week, so a row's
percent is its tokens times the week's percent per token (cache reads
included; the meters read whole percents, so a small figure is coarse). The
dashboard's cost panel (`week_spend`), its quota panel (`collect_share`) and
`harness_report.py` all call it; `dashboard.py` finds the readings
(`week_readings`).

- `pool_of(row)` is the pool a ledger row's tokens came out of: an `agy` row
  by its model (the Gemini models or the Claude and GPT group), an
  `opencode-go/` model the Go week, an `openai/` model the ChatGPT Plus
  week, a bare Claude model the Claude week; any other provider-prefixed
  model (the paid credit, a free tier, a local server) draws no weekly
  pool.
- `convert(placed, resets, readings)` is the conversion for one pool, and
  `weekly` groups the merged steps by the week their newest row fell in.
- A week with no reading, a row without tokens or a time, and a pool with no
  reset time known are unconverted and add nothing: the figure is
  `unmeasured`, never a guess.

The tests are `//tools/agents:quota_share_test`.

## cost_model

What each role and model costs and delivers, measured from what the harness
already records (`tools/agents/cost_model.py`, plan step 25.117; the model
chain's cost-aware pick and the dashboard's plan view read its JSON). The
command finds the inputs (the ledger, foreman's runs, the meters, the commits
on main, the dashboard's state); `cost_data.py` makes the answers from plain
values, and `dashboard_base.py` holds the parsers of times, the ledger and the
plan's files that `dashboard.py`, `cost_data.py` and `pool_price.py` all read.
The dashboard's refresh calls `cost_data.py` itself for its plan section, so
that `dashboard.py` imports no module that imports it.

```bash
python3 -I tools/agents/cost_model.py data [--root DIR] [--since T] \
    [--until T] [--json]
bazel run //tools/agents:cost_model -- data --json
```

`data` prints a table, or with `--json` the data itself (`cells`, `rates`,
`per_merged_step`, `window`, `notes`, `sources`). `--since` is inclusive and
`--until` exclusive; both take an ISO time or date (a bare date is UTC). The
repository root is found as `harness_report.py` finds it.

**Jobs.** A job is one foreman session: `tokens.json` under
`~/.cache/dcfs/foreman-runs/STEP/` lists the worker, fix and review sessions of
a run with the model that answered, not the alias asked for (a review that
asked for `haiku` and was answered by `claude-sonnet-5-5` is Sonnet's), their
tokens and, for Claude sessions, `cost_usd`. A ledger row that names no such run
is one job, with the role of its `task_class` (mechanical, implementation,
investigation and protocol are `worker`; `style-review` is `review`), of
foreman's `mode` (a `read-only` run is a `survey`) or of its agent (the
Explore agent is a `survey`). Rows that fit no role are `trial` or
`unclassified`. A foreman row is split into its sessions only when the
sessions' tokens add up to the row's, so a rerun that replaced the run's files
is not mixed in; otherwise the row is one job and a note says so. A ledger row
that records only an alias (`haiku`) is listed under it, marked `(alias)`,
because the model that answered is not known.

**Cells.** One cell per role and model: the jobs, their tokens (input, output,
cache reads plus creations, as the ledger counts), the pools the jobs drew with
each pool's percent of its week and the jobs left unconverted, the dollars of
paid API rows, and the outcomes. The percent is `quota_share.job_pct`:
the job's tokens times the percent per token of its week, the figure
`quota_share.convert` gives a step, from the same readings the dashboard uses.
Every job is given to `convert`, so a week's rate does not depend on the window
asked for. A pool is a weekly pool of `quota_share.POOLS`, `paid:anthropic` or
`paid:google` (the OpenCode providers billed per token; a paid row has no
weekly percent) or `unpooled` (free or local).

- Dollars are for paid rows only, and are the `cost $N` their notes record; a
  paid row whose notes record none is `unmeasured`, not free.
- `list_usd` is the list price the `claude` CLI reports for a session of the
  plan (foreman's `cost_usd`); it is not money paid and is no dollar column.
- Workers' outcomes: `merged` and `not_merged` count the jobs by their step
  (the parent for delegated work), a step being merged when a ledger row says
  so or a commit on main starts with its number; `fix_rounds` sums the ledger's
  `rounds` column of the worker's row (the number of review rounds or
  revisions) and counts the rows that recorded none as
  `fix_rounds_unmeasured`.
- Reviewers' outcomes: `findings` by severity and `fixed`, the findings whose
  outcome says fixed (`dashboard.outcome_kind`), from `review-findings/`. A
  finding is the reviewer's by the model its reviewer column names, so it may
  stand in a cell with no job (the reviewer ran as a subagent, or under an
  alias).
- Nothing measured is 0. A figure with no source is `None` in the JSON and
  `unmeasured` in the table; a sum over jobs is `None` if none had the figure
  and says how many are left out if some did not.

**Per role and model.** `role_costs`, the cost of a merged step per role,
model and pool, which the model chain's pick weighs: `steps` (the merged steps
that drew the pool), `unmeasured` (those with a job left out of the figure, as
below), `per_step` (the mean of the others, `None` if there are none) and
`unit` (`pct` of the pool's week, or `usd`). It covers every job before the
window's end whatever its start, as `rates` does, since a model's cost for a
step is a property of the model and the more steps it is measured over the
better; a step that did not merge and a model that draws no pool (free, local)
are not in it.

**Per merged step.** For each pool, what the merged steps in the window drew
(`per_merged_step.pools`): `drew` (the steps that drew it), `unmeasured` (the
steps with a job left out of it, which are kept out of the total and the means,
as `quota_share.weekly` does), `total`, `per_drawing_step` and `per_merged_step`
(the total over all measured merged steps, a step that did not draw the pool
counting as zero: what the next merged step is expected to draw, which the
price below uses). A merged step with a job in the window counts with its jobs
from before the window's end, so one whose worker ran before the window is not
understated and a job after the end is not counted.

The orchestrator's own Claude sessions are the `orchestrator` role, one job
per session and UTC day, from the rows the Stop hook logs (`dashboard_lanes`);
the weeks before that hook have none. What is not measured: a Claude session
run by hand, a paid row whose notes record no cost, Go (the ledger rows carry
no cost and the dashboard keeps one week of its readings), and any pool or week
with no reading.

The tests are `//tools/agents:cost_model_test`, over the fixtures in
`tools/agents/testdata/cost_model/`.

### price

What one more unit of use costs in each pool now (`pool_price.py`; plan step
25.117 slice b, read by the model chain's cost-aware pick):

```bash
python3 -I tools/agents/cost_model.py price [--days N] [--state FILE] [--json]
```

It reads `state.json` (`dashboard.py refresh` writes it) for the pools, the
plan README's Queue for the demand, and the ledger for the cost, and prints one
price per pool or, with `--json`, `pools`, `exchange`, `forecast` and `notes`.
`--days` (default 7, a weekly pool's length) is the window that measures the
merge rate and the cost per merged step: the days before now, so a job
dispatched after now is not in it.

**The unit** is the pool-point: one percent of a weekly pool's allowance. A
price is in pool-points per pool-point (`pp per pp`), so 0.5 says that using a
point of the pool costs half a point.

**The price of a weekly or monthly pool** is

    price = min(1, demand / left)
    demand = min(queue_steps, merge_rate x days_to_reset) x points_per_step
    left = 100 - used_pct

- `left` is the points the meter has not read as used. The pool's `target`
  (95) paces the dashboard's pools; it does not limit the price.
- `days_to_reset` is the pool's `resets` less now.
- `queue_steps` is the steps the Queue of `docs/plan/README.md` has not done
  (`dashboard.parse_queue`): an item counts the steps it names (a range counts
  each) and an item that names none counts one; an item with no status word
  counts, as the dashboard's "next" list does. A plan with no Queue section
  prices nothing, with a note.
- `merge_rate` is the merged steps that have a job dispatched in the last
  `--days` days, over `--days` (merged as in `data`: a ledger verdict or a
  commit on main). The ledger records when a job was dispatched, not when its
  step merged, so a step merged this week whose jobs were all dispatched
  earlier is not counted, and one dispatched this week and merged later is
  counted when it merges. The queue is taken to be worked at the pace of the
  last week.
- `points_per_step` is `per_merged_step.pools[pool].per_merged_step` of `data`
  for the same window: the points the merged steps drew from the pool, a step
  that drew none counting as zero. A pool no merged step drew has demand zero
  and price 0; one whose figure is unmeasured has no price.

Its reasoning: a point still unspent at the reset is lost, so using it earlier
costs nothing, while a point that will be wanted before the reset must be
bought elsewhere if it is used now. The pool is expected to be short by the
share `demand / left`, so that share of the replacement price is the price of
a point. The replacement price is 1 by the definition of the unit (below), so
the price is at most 1: a pool that will run dry before its reset, or has run
dry (`left` 0), costs a point of the paid API. The demand is the work to the
reset, so it shrinks to nothing as the reset nears and the price falls to zero
there (and is zero for a window that has reset). A pool exactly on the pace that
spends it fully has price 1 until its reset: each point has another use.

**Paid API** keeps its dollar price: a dollar is a dollar whatever the demand
or the date, and its price is the exchange rate, the points a dollar costs
(`pp per usd`), so a job that cost $4 costs `4 x rate` points. The Anthropic
credit's rows (`paid:anthropic`) and the Google key (`paid:google`, billed per
token, no pool configured) have the same rate.

**The exchange rate** is `100 / (ceiling_usd x 7 / period_days)` of the credit
pool in `pools.toml`: russ budgets the paid API as a credit to spend fully each
period ($200 a month, russ's figure; Main, 2026-10-22: "land a little
short of $200, then stop until the reset"; the configured
`ceiling_usd` and period are `testdata/pools.example.toml`'s) and every
subscription to be spent fully each week ([spend perishable
quota](/docs/rules/process/spend-perishable-quota.md)). Both are one budget
per period to use up, so the credit's week (its ceiling over its period,
scaled to 7 days) is set equal to a pool's 100 points. For a $195 ceiling
over the 31 days to 2026-11-07 that is $44.03 a week and 2.27 points a
dollar; $200 over 30 days gives 2.14. With no credit pool that has a period,
the rate and the paid prices are unmeasured.

What the rate does not know: a point of a subscription may buy much more than a
credit week's share of work. On 2026-10-24 the Claude week's sessions with both
figures were $172.50 of list price (`list_usd`) over 22.6 points, $7.62 a point,
against the $0.44 a point the budget rate gives. The rate is russ's budget, as
the brief asked, not a measured exchange of work; the cost-aware pick may
calibrate it with `list_usd` per point from `data`.

Pools that only cap use (`session`, `daily`) carry no price. A monthly pool with
no weekly cost data (`OpenCode Go`, whose week is the pool that is converted)
and a pool with no reading have no price, with the reason beside it.

The tests are `//tools/agents:pool_price_test`.

### plan

Each weekly and monthly pool with its reserve, its price and its spend
forecast, how busy the free pools were, and each role's pick (`cost_model.py`;
plan step 25.117 slice d, the reserve and the busy rows 25.128; the dashboard's
two cost-model panels draw it):

```bash
python3 -I tools/agents/cost_model.py plan [--days N] [--state FILE] [--json]
```

It reads what `price` reads, and the model chains and their availability marks,
and prints a line per pool or, with `--json`, `now`, `forecast`, `pools`,
`free_pools`, `picks` and `notes`. The dashboard's refresh collects the same
as the `plan` section of `state.json` (`dashboard.collect_plan`, over
`cost_data.plan`); there the steps that landed on main are the week's commits
of the `landed` section, so the refresh does not read all of git.

Per pool:

- `reserve`, `reserve_curve` and `spend_forecast` (25.128): the pool's
  `cost_reserve.reserve` (below, "reserve": what it keeps for deciding
  reviews, what is free, its gate state), the reserve at the same twelve
  steps as the price curve, from now to the reset where it is 0, and
  `cost_reserve.forecast` at the spend rate of the last six hours
  (`burn_rate`): `points` from now to where the remaining points fall to the
  reserve (`crosses`) or else to the reset, `null` where there is no rate (one
  reading, or none in the last six hours' reach) or nothing left.
- `target`, `elapsed_pct` and `gap_pct`: the even-pace line from the window's
  start (0%) to its reset (100%), where it stands now and `used_pct` less it.
  The dashboard no longer draws or prints them: an even pace is not the target
  of a perishable pool (25.128).
- `spent`: the points of the pool's window, oldest first: the window's start
  (0), each meter reading in the window (`dashboard.week_readings`: the Claude
  week's are `budget.json`, the others' the saved panels, `quota.json` and the
  history of pools, which keeps one week) and the current reading. Readings
  of an earlier window and readings after now are left out.
- `forecast_pct`: `used_pct` plus `demand_pct`, the demand `price` computes
  (`min(queue steps, merge rate x days) x points per merged step`); it is
  unmeasured (`None`) where `price` has none, and may pass 100, which says the
  pool will not hold the queue's work.
- `price` and `curve`: the price now, and the price at twelve equal steps from
  now to the reset (`CURVE_SAMPLES`), each computed by `pool_price` at that
  time with the points left at the reading. It is therefore the price if
  nothing more is spent before the reset, and ends at 0 there.

`facts` has, for each role and each entry of its chain, what a pick weighs:
`pool` (a weekly pool, `paid:PROVIDER` or `unpooled`), `price` and
`price_unit`, `per_merge` and `per_merge_unit` (`pp` or `usd`),
`merged_steps` (the measured steps behind the mean), and `price_why` and
`per_merge_why` where a figure is `None`. `model_chain.py pick` reads this
section of `state.json`; the dashboard's refresh is what writes it.

`free_pools` has one entry for each of nvidia, cloudflare-workers-ai and
yubaba, the free, rate-limited pools whose idle hours are lost for good
(`cost_data.free_pool_busy`): `hours`, 24 hourly bins from 24 hours before the
end of the current hour, each with the `jobs` and `tokens` of the ledger rows
dispatched in it by a model of that provider (a row with only a date has no
hour and is left out; work the ledger does not record, such as `cf_daily.sh`,
is not counted), and the totals `jobs` and `idle_hours`.

`picks` has, for each role with a chain, `model` (the model `pick` would
answer, by `pick_cost.choose` over the entries not covered by a mark (for a
role that is not a deciding reviewer, a `PROVIDER@non-deciding` mark too) and
whose provider's pool is not paused or exhausted, as `dashboard.collect_chains`
reads them; `None` if every model is blocked), its `pool` (a weekly pool,
`paid:PROVIDER` or `unpooled` for a free or local model), the pool's `price`
and `unit`, the entry's `cost` (`price x per_merge`), `why`, `candidates` (the
rows of `pick --explain`: `entry`, `tier`, `pool`, `price`, `per_merge`,
`cost`, `penalty`, `total`, `note`) and `skipped`, the models passed over with
the reason. `model_chain.py pick` also gates an OpenCode Go model by the Go
console's windows, which it reads over the network; the plan does not, so a Go
model whose window is used up shows as the pick here while `pick` passes over
it.

The tests are `//tools/agents:cost_model_test` (`PlanPoolTest`,
`ReservePlanTest`, `FreePoolBusyTest`, `PicksTest`, `FactsTest`,
`TieredPicksTest`, `PlanCommandTest`) and, for the page and the text view,
`//tools/agents:dashboard_test`.

### reserve

What a perishable weekly pool keeps for deciding reviews until its reset, and
what is free to spend (`cost_reserve.py`, run by `cost_model.py`; plan step
25.128):

```bash
python3 -I tools/agents/cost_model.py reserve POOL [--days N] [--state FILE] \
    [--json]
```

A pool that resets unspent is lost, so it is spent fully and in bursts: the
target line of `plan` is not the target. `opencode-go/deepseek-v4-pro` and
`opencode-go/kimi-k3` are entries of the `[dcfs-reviewer]` chain
(`config/model_chains.toml`), the first its first entry and its only one of
tier 0, and the pool keeps a reserve for their reviews. Whether that still
gives the reserve a reason, now that `docs/rules/process/one-review-bar.md`
refuses their MERGE as a deciding round, is row F1186. The reserve:

```text
reserve = min(queue steps, merge rate x days to reset) x points per review
free    = remaining - reserve
```

The merge rate and the queue are `price`'s. The points per deciding review are
the mean of the pool's review jobs of the last `--days` (`cost_data.recent_jobs`
converts each to a share of the week as `data` does; a read-only foreman run
started with `--deciding-review` records that in its ledger note and counts as
a review, any other as a survey). With fewer than three measured, the output
says so (`review.why`) and uses a default, cited at `cost_reserve.py`: 7.2
points for the Go week, from the two kimi-k3 reviews of 2026-10-24. A pool with
no default and fewer than three measurements keeps no reserve, and says so.
The reserve is at most 100, the pool.

The Go week is read from the Go meter now, with the five-hour window
(`opencode_go.py`), not from the dashboard's last refresh; the other pools are
read from `state.json`. The result has `remaining_pct`, `reserve_pct`,
`free_pct`, `resets`, `expected_merges`, the `review` and `job` figures, `state`
and `why`; the text prints the same.

The **state**, and the exit status a script can test:

| exit | `state` | meaning |
|---|---|---|
| 0 | `open` | any job may spend: something is free |
| 10 | `reviews only` | nothing is free; only a deciding review may spend |
| 11 | `closed` | nothing may spend: the pool is used up, its five-hour window is at 95% or more, or it could not be read as current |

Any other status is no verdict: 2 is a usage error or an unreadable meter
(`opencode_go.py`), and the script should treat it as 11. go-feeder's
`~/.cache/dcfs/go-feeder/drive.sh` is outside the repository and is not
changed here; it can ask before each request:

```bash
python3 -I tools/agents/cost_model.py reserve 'OpenCode Go week' >/dev/null
case $? in 0) ;; 10) [[ $kind == review ]] || exit 10 ;; *) exit 10 ;; esac
```

(`10` is what drive.sh already exits on a usage limit.) The gate foreman
applies is the same function (`cost_reserve.gate`): a job that is not a deciding
review is refused when `remaining - cost` would fall below the reserve, a
deciding review only when the state is `closed`.

The tests are `//tools/agents:cost_reserve_test`.

## test_first_tool

Checks one slice of a step branch for test-first evidence (plan step 25.52).
It lives in `//tools` (C++, `tools/test_first.h`) and is listed here because the
orchestrator runs it at merge, like the other tools in this file. Run it from
the lane that holds the branch; the work tree must be clean:

```bash
bazel run //tools:test_first_tool -- --first=REV --last=REV \
    [--bazel_flag=FLAG[,FLAG...]] [--workspace=DIR]
```

`bazel run` takes no `--config=fast` here (it is not defined for `run`); pass
it to the inner `bazel test` with `--bazel_flag=--config=fast`.

- `--first=REV`: the slice's first commit, the one that adds or changes only
  tests, with their evidence (below). `--last=REV`: the slice's last commit.
  Both are explicit because the implementer's slice report already names them.
- `--bazel_flag=FLAG[,FLAG...]`: added to `bazel test`, e.g.
  `--bazel_flag=--config=fast`. It is one comma-separated list, not repeatable
  (the last occurrence wins), so a flag value cannot contain a comma.
- `--workspace=DIR`: the checkout; default `$BUILD_WORKSPACE_DIRECTORY`, which
  `bazel run` sets.
- `--bazel_gate=FILE`: this directory's `bazel_gate.py`, which runs the tool's
  `bazel test` (`python3 -I FILE bazel test ...`, "bazel_gate" above); the
  `bazel run` passes it. A tool with none, or with one that does not exist, has
  no verdict (exit 2), and so has one whose gate cannot run Bazel (output that
  starts `bazel_gate: ` with exit 1, which is also Bazel's code for a failed
  build).

What it does:

1. Refuses a dirty tree and a first commit that is not an ancestor of the last.
2. Lists the files of the first commit. Each must be a test file, one table in
   `tools/test_first.cc`: `*_test.cc`, `*_test.py`, `*_test.sh`, `*_test.bzl`
   (Starlark tests), `testdata/`
   and `testonly/` directories, the `test/`, `formal/known_bugs/` and
   `formal/limitations/` trees, and `BUILD.bazel`. Two kinds of file that
   are no test files may ride with them, since neither changes behaviour
   (row F1381): a file of `docs/plan/notes/NAME/captures/` that the commit
   adds or changes and whose header has a field `exit: N` with N not 0,
   before the line `---` that ends the header; and the row
   `docs/plan/followups/F<n>.tsv` when the commit's subject names it as
   its owner: `F<n>: ` at its start, or right after `plan: `, `process: `,
   `notes: ` or `agents: `. A capture that records no failure, a file outside
   such a directory, another row and a deleted capture or row are refused
   like any other file. A touched `BUILD.bazel` is
   read as rules (by the pinned buildozer, at the commit and at its parent):
   every new, changed or removed rule must be a
   `*_test`, a `test_suite`, `testonly` or generated by a test, except that a
   `filegroup` whose `srcs` differ only by test files (same kind, visibility
   unchanged) is allowed; a rule that was production may not become
   `testonly`, and no visibility may change.

   The rules are those buildozer can name. It reads syntax and evaluates
   nothing, and its `print label` prints nothing for a call whose `name` is
   no string literal. That covers every call of a list comprehension, the
   shape of `formal/BUILD.bazel`'s generated tests
   (`[tla_trace_log_test(name = "trace_%s_test" % test, ...) for ...]`), and
   a call in a `for` block. It labels a rule named after its package by the
   package alone (`//p`), and gives that implicit name to the one unnamed call
   of a file. buildozer's `print kind startline endline` lists every call, so
   the calls that are no named rule are known. Those of `package`,
   `exports_files`, `glob` and `select` make no rules and are left out. Which
   rules the other calls make is unknown, so if a BUILD file has any of them
   at the parent or at the commit, and the commit changes a line of code
   outside its named rules (a new or removed comprehension, an entry of the
   dict it iterates, a line of its call, an assignment, a load) or on a line
   a named rule shares with such a call, the tool
   gives no verdict (exit 2), with a message that names
   `docs/rules/process/fail-no-answer.md`, the calls and the lines. A pass
   would judge the slice without those rules: they might be tests that never
   ran, or production rules. A hunk header of `git diff` that the tool cannot
   read is no verdict as well, since that hunk's lines are unknown. The shape
   with a verdict is a new test written as a call at the top level with a
   literal name (and literal file attributes), and nothing else of such a
   file changed in the first commit.
   Sources: the buildozer README at v10.1.0 ("Buildozer works at the
   syntax-level. It doesn't evaluate the BUILD files"; `print` and its
   special attributes), its `cmdPrint` (`label` prints nothing when the rule
   has no name) and `File.Rules`, which walks into comprehensions and `for`
   blocks (`edit/buildozer.go`, `build/rule.go`, `build/walk.go`), and
   `//tools:test_first_buildozer_test`, which runs the pinned binary on each
   shape.
3. Finds the test targets that own those files and runs them at the first
   commit, expecting failure, and at the last, expecting a pass. The tool runs
   no `bazel query` of its own (F200: the graph is Bazel's cached build
   output, not a lock workaround, see `tools/test_graph.h`): `bazel run`
   passes it two genquery outputs,
   `//tools:test_graph` (the repository rules the tests reach, with their
   `srcs` and inputs) and
   `//tools:test_list` (the test targets), as `--test_graph` and `--test_list`.
   Owners are test rules of any kind (not only cc, py and sh): the
   tests that read a changed file (it is among their inputs, directly or
   through other rules, as `tests ^ rdeps` would say). A `.bzl` file is no
   target, so the owners of a changed `.bzl` test file are every test of every
   package whose BUILD file loads it, directly or through another `.bzl` (read
   from the `load` statements at the commit). The first commit's BUILD files are
   read with the pinned buildozer (`--buildozer`). A test the first commit adds
   is not in the graph (at merge it is main's), so a new `*_test` rule of
   those files owns a changed file that one of its file attributes names:
   `srcs`, `data`, `config` and `spec` (`tlc_test`), or `log`
   (`tla_trace_log_test`). Another attribute, such as `args`, credits
   nothing.
   A target that passes at the first commit is listed (`passed at first`) and
   rejects the slice only if a changed file is in that test's own `srcs` (a
   file it only reads as `data`, as a lint test reads every `tools/` source,
   does not count; the test's `_bin` beside it does), or if nothing failed at
   all.

   An owner that is incompatible with the configuration the tool runs under (a
   `target_compatible_with` the host does not satisfy, such as
   `//dcfs:asan_runtime_test`, which needs `--config=asan`) is skipped: the
   report lists it (`skipped (incompatible): TARGET`), it counts as neither
   passed nor failed, and the slice is judged by the owners that ran, which are
   the only ones run at the last commit. A slice whose every owner is skipped is
   rejected with a reason naming them ("nothing was shown to fail"); pass the
   configuration they need with `--bazel_flag` to run them. Source: Bazel's
   platforms documentation, "Skipping incompatible targets"
   (https://bazel.build/extending/platforms): an explicitly requested
   incompatible target is an error ("Target //:t is incompatible and cannot
   be built, but was explicitly requested."), and
   `--skip_incompatible_explicit_targets` (listed by `bazel help test`) skips
   it "silently". The tool does not pass that flag, because a silent skip
   names nothing, and a target missing from the summary could as well have
   failed to analyze. It reads Bazel's notice for each owner instead; an
   `ERROR:` of another reason in the same run stays, and
   with it the failure.

   A slice that changes a `.bzl` test file (a deleted one is refused: "deleting
   a Starlark test file is no tests-first slice") is held to more, since every
   test of the loading packages is an owner (orchestrator's ruling, 25.83
   round 3, H1):
   - (a) A target is the slice's own only if its own BUILD statement changed:
     in a package that loads the `.bzl` and whose BUILD file the first commit
     changed, a statement that a hunk of `git diff -U0` lies in and that made a
     rule new or different from the parent's text. The rules, and the lines
     each statement fills (its call line to its closing `)`), are what the
     pinned buildozer prints for the BUILD file at each commit
     (`print kind label startline endline attrs`): it reads the file as syntax,
     so indentation and the lines after a statement never lengthen it. A hunk
     counts only if it adds or removes a line of code inside a statement,
     judged line by line (a hunk that changes a comment there and adds code
     elsewhere does not count), so a comment, a blank line, an assignment or a
     deletion between two rules (outside any statement), an edit after the
     last rule, and a comment inside a statement credit none. A removed line
     of code counts where the hunk's added lines stand, or, for a pure
     deletion, between the lines on both sides of it. A call in a top-level
     `for` block or a list comprehension is not listed among the rules, so it
     is credited nothing (and a change to it is no verdict, above); one with
     a literal name inside an `if` block is listed but cannot be printed,
     which is no verdict. All the rules of a touched statement are the
     slice's. A rule whose text changed
     only through a macro's `.bzl`, with no such hunk in its statement, is
     not.
   - (b) It must fail with a test failure: the summary line `FAILED in`. A
     target that failed to build, timed out or has no status is not credited.
     If none of the slice's targets fails the slice is refused with "no test
     the slice adds fails at the first commit"; a failure of any other test
     that loads the file does not count.
   - (c) Every one of the slice's targets must fail: one that passes at the
     first commit refuses the slice, named in the reason, even when another
     fails; so does one that timed out, failed to build, has no status or was
     not run ("did not fail at the first commit").
   - H1 credits a target, not a case; a case added to a target whose BUILD
     statement is unchanged is not seen.
4. A build failure at the first commit counts as failing and is labelled
   `build failed`, with its first five `ERROR:` lines; the reviewer confirms
   they name a symbol or target the code commit adds. It is refused when no
   `ERROR:` line names a test file or a test of the slice (for a Starlark test
   file, the slice's own targets by (a), not every test of the loading
   packages). A name counts only whole on its right and as a suffix on its
   left: `//dcfs:foo` is not in `//dcfs:foo_bar` or `//dcfs:foo/bar`, and
   `dcfs/foo_test.cc` is in `x/dcfs/foo_test.cc` (an absolute path) but not in
   `dcfs/foo_test.cc.orig`.
5. Checks the starting branch out again, also when Bazel breaks.

The report (stdout) is what the merge record quotes: `ACCEPTED` or `REJECTED`,
the targets, the failing test names at the first commit (one `failing:` line
each) and the reasons for a rejection. Exit code 0 is accepted and 3 rejected.
Any other code means no verdict: 2 when the check could not be made or the
usage is wrong, and 1 for a flag Abseil does not know.

## diff_coverage_check

Checks that every line and branch a range of commits adds or touches is covered
by a test, or listed in `docs/coverage.md` with its reason (plan step 25.39a;
AGENTS.md: new code arrives fully covered). The coverage gate checks only that
the total does not fall below the baseline. It is one command in
`//tools/diff_coverage` (Python, reusing the lcov parser of
`tools/coverage_diff.py`) and is listed here because the orchestrator runs it
at merge, beside `test_first_tool`:

```bash
cd ~/Sources/dircachefs/lanes/lane-N
bazel run //tools/diff_coverage:check -- --base=FIRST^ [--lcov=PATH]
```

- **It writes nothing into the source tree**. It used to take a report
  and a diff from a gitignored directory inside the tree, through two label
  flags, and a session that may not write there could not run it; a check that
  writes into the tree it produces evidence for also leaves that tree
  different. Now it makes the diff itself (the `git diff` that
  `DIFF_COMMAND` in `diff_coverage_run.py` holds, with Git's myers algorithm
  whatever the user's `diff.algorithm` says, read from a pipe), reads the
  report where it is, and cuts the report with `.github/ci/filter_lcov.sh`
  through a pipe (a report that is already cut is unchanged). The tree can be
  read-only. `ci-coverage/` in CI is written by `.github/ci/coverage.sh`, the
  coverage step, not by this command, which only reads it.
- `FIRST` is the slice's (or the step branch's) first commit; `FIRST^` is the
  base, so the first commit's tests are in the diff. `--head=REV` (default
  `HEAD`) ends the range. The workspace is `BUILD_WORKSPACE_DIRECTORY`, which
  `bazel run` sets; a relative `--lcov` is relative to where `bazel run` was
  run.
- The lcov is Bazel's combined report. Without `--lcov` it is
  `bazel-out/_coverage/_coverage_report.dat`: the report of the last
  `bazel coverage` run, read through the `bazel-out` symlink (the output path
  holds `_coverage/`). With it, any report, the raw one or the one CI publishes
  (`ci-coverage/coverage.lcov`: `SF`, `DA` and `BRDA` records of `dcfs/`,
  `bench/` and `tools/`); it must have been made at `HEAD`: the line numbers of
  the diff are the line numbers of the report. Take it from the CI run of the
  pushed commit (artifact `coverage-lcov`) or make it by running
  `.github/ci/coverage.sh --config=presubmit`: 40:50 with the test cache off
  and the build cache warm, 12 s when nothing changed (F277c cost note). A
  lane does not make it: the pre-merge record runs the check on the affected
  tests ("The diff-coverage part").
- Why it is not a Bazel test any more: a test's inputs are declared files, and
  the only way to hand it a report and a diff the commands made was a
  directory in the tree. The verdict is a function of the report, the range and
  `docs/coverage.md` all the same; what the cache gave (a rerun on the same
  three comes from it) costs seconds here.
- What it names: `dcfs/a.cc:12: branch 0.1 was never taken: <line text>` for a
  branch of a changed line, `dcfs/a.cc:11: line has no hit: <text>` for a
  changed line, and `dcfs/b.cc: no coverage record` for a changed non-test
  `.cc` (under `dcfs/`, `bench/` or `tools/`: a `tools/` or `bench/` one passed
  unnamed until F277c) that no instrumented binary links. A changed line with
  no DA record is not executable and is not checked; a line the change did not
  touch is not named however uncovered. Checked: `.cc` and `.h` files under
  `dcfs/`, `bench/` and `tools/`. Exit 0 when nothing is uncovered, 1 when
  something is, 2 when there is no verdict (no workspace, no report, git
  failed, a table row without a reason, a missing section, a file name git
  quoted).
- Exemptions are the table under `## Exempt changed lines` in
  `docs/coverage.md`: file, a substring of the line's text, a reason.
- Self-checks: `//tools/diff_coverage:diff_coverage_test` (an lcov file and
  diffs: an uncovered new branch, line and block refused; a covered change, a
  listed line, a deletion and an untouched uncovered line accepted),
  `//tools/diff_coverage:diff_coverage_run_test` (the command over repositories
  made in a temporary directory: the same verdict as the two-input form on the
  same range, the empty range, the tree byte-identical, a read-only
  checkout) and `//tools/diff_coverage:no_input_dir_test` (nothing names the
  old directory). `bazel test //tools/...` runs them; the empty range is the
  check on an empty diff.
- CI: the `coverage` job runs it on the report it just made, over
  `github.event.before..HEAD` (pushes) or the pull request's base and the
  merge commit (`//tools:ci_diff_coverage_test` pins the call).

## gated_files_tool

Checks a range of commits for changes to the files only russ may change (plan
step 25.62, `docs/plan/process.md` 4c, `rule-russ-gated-files`). It lives in
`//tools` (C++, `tools/gated_files.h`) and is listed here because the
orchestrator runs it at merge, beside `test_first_tool`:

```bash
bazel run //tools:gated_files_tool -- --first=REV --last=REV [--workspace=DIR]
```

- `--first=REV`: the first commit of the range, included. `--last=REV`: the
  last. Run it over the whole branch (`--first` is the branch's first commit),
  since an approval may be in a later commit than the change. `--workspace=DIR`:
  the checkout; default `$BUILD_WORKSPACE_DIRECTORY`, which `bazel run` sets.
  The work tree may be dirty: the tool only reads commits.
- The gated files are the lines of `tools/gated_files.txt` (`path | rule`, `#`
  comments), read at `--last`, and the list itself, which is gated whatever it
  lists. A list that is missing there or has a line without a rule, or a path
  twice, is no verdict.
- A file counts as changed when any commit of the range (the first included;
  a merge commit against each parent) adds, modifies or deletes it. A rename
  is a deletion and an addition.
- The approval is a line in the message of any commit of the range, starting at
  the first column:

  ```
  Russ-approved: tools/approved_macros.txt (russ, 2026-10-19: "ok")
  ```

  the path, then `(russ, `, a date `YYYY-MM-DD`, `: "`, his words and `")` at
  the end of the line; one line per file; the words are not empty and may hold
  quotes and parentheses. A line that starts with `Russ-approved: ` and is not
  of this form (another approver, no quote, a bad date, extra text) is
  reported whole as malformed and refuses the range, so a typo is not skipped.
  A line for a file the range does not change is ignored.
- The tool cannot tell his words from invented ones. The orchestrator asks russ
  and copies what he wrote; it never writes the line before he answers, and
  workers and subagents never write one (`rule-russ-gated-files`).
- `dcfs/coverage_baseline.txt` is not gated but checked (plan step F242,
  `rule-coverage-baseline`). When any commit of the range changes it, the tool
  reads it at the first commit's parent and at `--last` (`lines 97.27` and
  `branches 83.97`, once each, two decimals) and refuses the range if a value
  is lower, or if no coverage run whose values equal every value that changed
  is cited by a line of any commit message of the range, at the first column:

  ```
  Coverage-run: lines 97.31 branches 84.05 (CI run 18342)
  ```

  the values the coverage gate printed (rounded to two decimals, as its note
  names them), then where the run is in parentheses. One run must have the new
  value of every value that changed; an unchanged value needs none. A line that
  starts with `Coverage-run:` and is not of this form is reported whole as
  malformed and refuses the range. A baseline that cannot be read at `--last`
  or is not of the form is a refusal; one that cannot be read before the range
  is no verdict. The tool cannot tell a run that happened from one that did not:
  a baseline above what CI measures fails the coverage gate.

The report (stdout) is what the merge record quotes: `ACCEPTED` or `REFUSED`,
the range, one `approved:` line per gated file the range changes (the quoted
words and the commit that carries them), a `coverage-baseline:` line for a
baseline that rose (the old and new values, the cited run and the commit that
cites it) and one `refused:` line per reason (each file without a line, naming
the commit that changed it; each lowered or unmeasured baseline value; each
malformed line). Exit code 0 is accepted and 3 refused. Any other code means
no verdict: 2 when the check could not be made or the usage is wrong (not an
ancestor, a bad revision, an unreadable list), and 1 for a flag Abseil does not
know.

The tests are `//tools:gated_files_test`: the unit tests over a scripted git,
and its self-check, the histories in `tools/testdata/gated_files/` (one
`.history` file each: `expect: refused` or `accepted`, the commits with their
files and messages, the list, optionally `range:`, and `before:` and `after:`
lines for the text of the coverage baseline), which the tool must refuse
(a change without a line, a line for another file, a malformed line, a line
outside the range, an edit of the list, a deletion, a lowered baseline, a raise
with no cited run) or accept.

## model_chain

### Routing seeds and local overlays

`config/model_chains.toml` and `config/pools.toml` are checked-in cold-boot
seeds. `model_chain.py:load_config` loads the required seed first, then
merges the local overlay by table key; local values win. Only the default
overlay under `~/.config/dcfs` may be missing; a path someone names
(`--chains`, `$DCFS_MODEL_CHAINS`, `$DCFS_POOLS`) that does not exist is an
error, not the seed. A missing seed is an error naming its path. Arrays,
including `models`, `tiers` and `[[pool]]`, replace as a whole rather than
appending, so a local file cannot remove one seed entry: it replaces the
whole list. One exception: a local `[[pool]]` that sets neither
`ramp_hours` nor `ramp_target` takes both from the seed's pool of the same
name (`admission.seed_ramps`); a local ramp key overrides them, and
`ramp_hours = 0` turns the ramp off. A local table that sets `models`
without `tiers` drops the seed's `tiers`, `tier_penalty` and
`non_deciding` (not its own), which would no longer match.

The chain overlay is `~/.config/dcfs/model_chains.toml`, with
`$DCFS_MODEL_CHAINS` or `--chains` selecting another overlay. The pool overlay
is `~/.config/dcfs/pools.toml`; `$DCFS_POOLS` selects another overlay instead.
Machine-specific accounts and paths belong in the local overlay; seeded
paths use `~` for the current HOME. Existing local files need not be copied
or edited to keep their precedence.

Lamport, the routing owner, keeps editing the local files. At milestones,
the seeds are refreshed from those files, with machine-specific values
removed or made HOME-relative. The repo seed is the cold-boot floor, not
the live state. `model_chain_test.py:RoutingConfigTest` and
`dashboard_test.py:PoolOverlayTest` exercise the real seeds, empty HOME and
local precedence; `cold_boot_test.py:ColdBootTest` checks them in a clone.

### Commands and configuration

Model chains (plan step 25.85): for each role, an ordered list of
`provider/model#variant`, and which of them are available now. The concept and
its rules are in `docs/plan/orchestrator.md`, "Model chains"; this is the
tool.

```bash
python3 -I tools/agents/model_chain.py [--chains PATH] [--state PATH] \
    [--dashboard-state PATH] COMMAND
```

- The chain overlay is TOML (stdlib `tomllib`): `--chains PATH`, else
  `$DCFS_MODEL_CHAINS`, else `~/.config/dcfs/model_chains.toml`. Each role
  table (`dcfs-mechanical`, `dcfs-implementer`, `dcfs-investigator`,
  `dcfs-protocol`, `dcfs-reviewer`, `dcfs-style-reviewer`,
  `dcfs-rules-reviewer`, `dcfs-researcher`, `dcfs-fact-checker`, `clerk`,
  `survey`)
  has `models` (first choice first) and optionally `non_deciding`, and may
  declare `tiers` and `tier_penalty` ("Cost-based pick", below).
  `[providers]` maps a provider to `free`, `local`, `subscription` (a weekly
  quota) or `paid` (the default). A file that does not parse or check exits 2
  with `PATH:LINE: message`.
  The example, with placeholder names, is
  `testdata/model_chains.example.toml`.
- Two provider names are foreman's routes, not OpenCode providers.
  `agy/MODEL` runs on the agy CLI (Gemini); it takes no `#variant`, because
  the level is in the model name (`agy/gemini-3.8-flash-high`).
  `max/MODEL[#EFFORT]` runs on the claude CLI, which spends the Claude
  subscription; `EFFORT` is one of claude's `low`, `medium`, `high`, `xhigh`
  and `max` (`max/claude-haiku-5-5#low`), or absent for claude's default. Every
  other provider is an OpenCode provider and runs on foreman's `opencode`
  backend. The file is refused (`PATH:LINE`) for an `agy` entry with a variant,
  a `max` entry with another effort, an OpenCode provider named `max` or `agy`
  (also in another case: `Max/...`), and `[providers]` naming `max` or `agy`
  as anything but `subscription`; the two are subscriptions without being
  listed, and `show` says `[subscription]`. `pick` prints such an entry as any
  other. Their weekly quotas are marked by hand from foreman's meter reading,
  `exhausted max --until WHEN --reason TEXT`; the mark covers every `max/...`
  entry and no OpenCode provider's, as it is keyed by the provider name. Nothing
  parses the meter.
- The state file is JSON: `--state PATH`, else `$DCFS_MODEL_AVAILABILITY`,
  else `~/.cache/dcfs/model_availability.json`. A mark on `PROVIDER`, on
  `PROVIDER/MODEL` (every variant) or on `PROVIDER/MODEL#VARIANT` covers the
  matching entries until its time; an expired mark no longer counts (the
  stored time is compared with the clock on every read; nothing removes it).
  Two commands that write at the same moment can lose one mark (each reads
  the file, then replaces it whole); the orchestrator runs them one at a
  time.
- Times come from the system clock, in UTC; the tests inject a clock.
- `catalogue` lists the models the connected providers offer that no chain entry
  and no screen record names, so a new model is noticed. It is read-only and
  reports; it exits 0 unless an argument or a file it reads (the chains file, an
  exclusion row) is bad; it reads no state file. The sources are
  `opencode models` (every connected OpenCode provider; of OpenRouter only the
  `:free` ids), `agy models` (the Gemini catalogue; its banner line has no tab,
  a model line is `ID<TAB>name`), and, for Claude, whose CLI lists nothing, the
  aliases foreman accepts (`haiku`, `sonnet`, `opus`) matched to the chains
  file's `claude-*` names; no paid API is called. A model is known when a chain
  entry, an `identity:` or entry argument in a `run.log` under `--runs DIR`
  (default `~/.cache/dcfs/foreman-13/runs`), or a `provider/model` in a table
  row of `docs/plan/notes/model-trial-*/*.md` or `docs/plan/notes/*screen*.md`
  (`--notes DIR`) names it, with or without the provider prefix, and `-fast`,
  `-flex`, `-ultrafast`, `#effort` and, on `agy`, a trailing `-low`, `-medium`
  or `-high` count as the same model. Each other model prints as one
  tab-separated line, `provider`, `model`, `pool` (the pools of `pools.toml`
  that draw it, else the `[providers]` kind of the chains file, else `unknown`),
  sorted, then `unscreened: N`; a source that fails prints
  `unreadable: COMMAND (exit N)`.
  A model that cannot be screened (no route, a context shorter than the screen
  prompt) goes in `config/dcfs-model-catalogue-exclusions.tsv` or the file of
  that name beside the chains file (`--exclusions FILE` replaces the latter):
  `MODEL<TAB>REASON`, `#` for a comment. An excluded model is not
  listed; `--show-excluded` prints those of the catalogue as
  `excluded<TAB>MODEL<TAB>REASON`.
  `model_chain_test.py:CatalogueTest` runs every source through a fake runner.

  ```bash
  python3 -I tools/agents/model_chain.py catalogue --show-excluded
  ```

Exit codes, the same for every command: 0 done, 2 usage or configuration
error (an unknown role, a role with no chain, a bad `--until`, a chain or
state file that cannot be read), 3 `pick` found the whole chain exhausted,
4 `from-error` was given text that is not an availability error, or a local
provider, so nothing is markable (0 there means an availability error: marked
with `--model`, only reported without it).

Commands:

- `pick ROLE [--explain] [--only ENTRY ...]`: prints the first available
  model, or for a role that
  declares `tiers` the available model of least loss ("Cost-based pick",
  below); then one `non-deciding MODEL` line per available extra.
  With `--only` (repeatable) the pick is among those entries of the chain
  and no other; an `--only` that is no entry of the chain is an error
  (exit 2).
  `--explain` adds the figures of every entry after those lines. When it does
  not take the first entry it writes
  `pick: skipped A (reason); B (reason)` to stderr, so a fallback is never
  silent; stdout and the exit code do not change. Exit 3 when the whole chain
  is exhausted (stderr names the role and each model's mark). An
  `opencode-go/...` entry with no mark is also skipped while a window of the
  Go plan is used up, `(opencode-go week window used up, resets TIME)`, one
  clause per window; the meter is read (`opencode_go`, below) when the first
  such entry is reached, once per pick, so a chain without one never touches
  the network. A used-up window gates the entry whatever the account's Extra
  Usage setting: nothing public says the balance pays past a window. The
  `non-deciding` extras go through the same gate. When the meter cannot be
  read, `pick` goes by the marks alone, as it did before, and writes
  `pick: cannot read the Go meter, not checking its windows: REASON` to
  stderr; REASON is the error's message, or only the exception's type when the
  reader broke in a way it does not name. An `openai/...` entry (Sol,
  ChatGPT Plus) is gated the same way by the Plus windows,
  `(openai five-hour window used up, resets TIME)`, read with `codex_meter`
  (below) at the first such entry; its stderr line is
  `pick: cannot read the ChatGPT Plus meter, not checking its windows: REASON`.
  See "ChatGPT Plus guard" below.
- `foreman-args ENTRY [--role ROLE] [--review ROLE]`: prints the foreman
  flags for a chain entry, one flag
  and its value per line, so a dispatcher passes them as they are
  (`$(... foreman-args ENTRY)` splits them into words). `max/M#E` gives
  `--backend claude`, `--model M`, `--effort E` (no `--effort` line without
  `#E`); `api/M#E` gives `--backend api`, `--model api/M`, `--effort E`
  (F1152); `agy/M` gives `--backend agy`, `--model M`; any other
  `provider/model#variant` gives `--backend opencode` and
  `--model provider/model#variant`, the whole entry, as foreman's opencode
  backend passes `--model` to `opencode run` unchanged and takes a variant in
  the model name (foreman, "OpenCode backend"). It reads neither the chain
  file nor the state (`--role ROLE`, a known role, adds `--role ROLE`
  before any review flags: foreman then routes the job through that chain
  and refuses a `--model` that is not its pick, F1029),
  unless `--review ROLE` is given: foreman refuses an agy
  review of a claude or opencode worker with no `--review-model`, so
  `--review ROLE` also prints `--review-backend` and `--review-model` of the
  reviewer `pick ROLE` chooses (a `max` reviewer's effort is dropped, foreman
  has no review effort flag). An `api/` reviewer prints
  `--review-backend api` and its whole entry, `#EFFORT` included, as
  `--review-model`: foreman runs that review on the API route. The pick's
  exit codes and stderr are `pick`'s (3: the chain is exhausted, nothing
  on stdout; 2: an unknown or empty `--role` or `--review` role, a role
  with no
  chain, an unreadable chain or state file). An entry that is not
  `provider/model[#variant]`, an `agy` entry with a variant, a `max` or
  `api` entry with an unknown effort or a reserved name in another case
  exits 2 with `foreman-args: 'ENTRY' why` on stderr and prints nothing.
- `exhausted TARGET --until WHEN --reason TEXT`: TARGET is a provider name or
  `provider/model[#variant]`. WHEN is an ISO 8601 time (UTC if no offset),
  `next-utc-midnight`, `+N` with `m`, `h` or `d`, or `cleared` (until
  `clear`). With `--non-deciding-only` (TARGET must be a provider) the mark
  is `PROVIDER@non-deciding`: it blocks the provider for every job but a
  deciding review, that is for every role but `dcfs-reviewer`,
  `dcfs-style-reviewer` and `dcfs-rules-reviewer` (`DECIDING_ROLES`), and
  for a reviewer's `non_deciding` extras. foreman sets it when the Go
  reserve refuses a job (below, "OpenCode backend");
  `clear PROVIDER@non-deciding` removes it.
- `clear TARGET`: removes the mark.
- `show`: every role's chain with `available` or `exhausted` and the mark
  (key, time, reason), and the provider kind.
- `from-error [--model MODEL] [--retry-after-ms N] TEXT`: classifies an
  OpenCode or provider error message. agy's "Individual quota reached ...
  Resets in 4h45m45s" is read first (the model, until that reset: the pool's
  five-hour window, at most a week, one hour when the line gives none;
  `docs/plan/notes/agy-quota-2026-11-01.md`). The rest go by the table
  `ERROR_PATTERNS` in the
  source (each row says where its text comes from): the free usage cap
  (provider, to the next UTC midnight), Workers AI's "used up your daily
  free allocation" (provider, to the reset of the day `cloudflare_meter.py`
  shows used up; nothing when it shows room, since foreman reads that
  meter before each Workers AI job; the next UTC midnight when it cannot be
  read), "Credit balance is too low"
  (provider, until cleared), "Invalid API Key" (provider, one hour: OpenCode
  prints it for client faults too), OpenCode's transport timeout "Timed out
  waiting for response headers" (the model, 30 minutes: a transport
  timeout is transient), OpenCode Go's "Go usage limit exceeded" (the
  provider, until the reset of the window the console's meter shows used up --
  the five-hour window, else the week; five hours when the meter cannot be
  read; the meter, `opencode_go` below, is read once, and only for this row's
  text) and HTTP 429 or `RESOURCE_EXHAUSTED` (the model, one hour, a guess
  unless the error has a reset time). `N` is the
  `retryAfterMs` of OpenCode's structured error, present when the provider
  sent `Retry-After` or `retry-after-ms`; only the 429 row reads it: a
  positive `N` marks the model for `N` milliseconds, at most 15 minutes, and
  zero, negative or absent keeps the hour (the spend-cap 429 never carries
  one). Without `--model` it only prints what it would mark, "would exhaust
  ... (pass --model to mark)", and exits 0. With `--model` it marks the model
  or its provider. Exit 4 with `not an availability error` for any other text
  (a bare `429` in a line number does not count), exit 4 with
  `not marked: the meter shows room` for a Workers AI refusal its meter
  contradicts, and exit 4 for a `local` provider, which queues instead of
  running out.

### Cost-based pick

(Plan step 25.117 slice c; the choice is `pick_cost.py`, the figures are those
of `cost_model.py`, `pool_price.py` and the dashboard.) A role whose chain
declares tiers is not given to its first available entry but to the available
entry of least loss to a merge (F965): the pool points its job takes from other
work:

```toml
[dcfs-implementer]
models = ["max/claude-sonnet-5-5#medium", "opencode-go/kimi-k3",
          "anthropic/claude-sonnet-5-5#medium"]
tiers = [0, 0, 1]       # one per model; the order is the order of fit
tier_penalty = 1.0      # pool points a merged step, for each tier down
```

**The cost of an entry** is `price x per_merge`, in pool points. Its **loss** is
that cost, or zero where the pool is free (price 0) or has a surplus: points
that its demand before the reset leaves unspent (the plan's `load`, demand over
what remains, at most 1; `cost_data.entry_facts` says `surplus`), which would
expire anyway and so displace no other work. A paid dollar has no surplus. The
total adds a fit penalty:

```text
total = loss + tier_penalty x (tier - best available tier)
```

- `price` is the price of the pool the entry draws, as `pool_price.py` makes it
  (`cost_model.py price`): points per point for a weekly pool, falling to zero
  at its reset, and points per dollar for a paid provider. `pick` does not
  compute it again: it reads it from the plan the dashboard's refresh writes.
- `per_merge` is what the merged steps drew from that pool in that role for
  that model, on average (`cost_data.role_costs`, from the same ledger and
  conversion as `cost_model.py data`): points of the weekly pool, or dollars
  for a paid provider (a dollar costs the exchange rate's points, so a paid
  entry's cost is also in points). The role is the job's role: the four worker
  roles of the chain (`dcfs-mechanical`, `-implementer`, `-investigator`,
  `-protocol`) share `worker`, the three reviewers (`dcfs-reviewer`,
  `-style-reviewer`, `-rules-reviewer`) `review`. A step that did not
  merge is not counted, and a merged step with a job that has no figure is left
  out of the mean and counted as unmeasured.
- A model that draws no weekly pool (the provider is `free` or `local` in
  `[providers]`) costs nothing in pool points: `price` 0 and `per_merge` 0.

**Where the tiers come from.** The chain's order is today's statement of fit
(russ, 2026-10-22: "first prioritize fit-for-purpose, then prioritize cost"),
but an order cannot say which neighbours fit equally, and equal fit is where
cost may decide. So the chain file says it, in `tiers`: one whole number from 0
per model, never falling down the chain (a later model is not of a better tier
than an earlier one), checked by `parse_chains` with the line of the fault. The
alternative, a rule from the order alone (every entry its own tier), cannot
let a cheap pool beat a scarcer one at the same fit, which is the case this
exists for. A chain with no `tiers` is decided by its order exactly as before,
which is the default; the live file declares none today, so no role changes
until the maintainer adds them.

`tier_penalty` is also in the file, and required with `tiers`: the points a
merged step may cost more to have the better fit. Nothing measures it (the
ledger counts fix rounds, not what a worse model's output costs to put right),
so it is the maintainer's figure, not a constant in the code, and it is per
role because the roles differ by an order of magnitude (on 2026-10-24 a Claude
Max review drew about 1 point of the week for a merged step and a protocol
worker about 6). Read the `per merge` figures of `pick --explain` for a role
and set it to what a better fit is worth in them. Tiers count from the best
available entry, so a blocked top tier does not penalise the next.

**An entry with no figure** has no price (no reading of its pool) or no cost per
merge (no merged step has used the model in the role, or every one has a job
without a figure), or is a paid provider with no pool or meter (OpenRouter,
until a meter is added; DeepSeek has one, below): it is unmeasured, never
zero and never a guess. Its loss is unknown: it ranks after every entry with a
known loss that admission does not refuse, and never stops the others being
compared (Main 444, Brooks's case of an unmeasured `gpt-6.1-sol`).

**The ranking.** The available entries are sorted by (`pick_cost.rank`):

1. whether admission refuses the entry now (`admission.pick_view`: a full
   pool, a busy slot, a stale meter, or for an `api/` entry the API
   route's refusal of a launch, `api_route.refusal`): a refused entry
   ranks last, so no job queues behind a busy slot while another entry can
   start now;
2. whether the loss is known, unknown after known;
3. the total;
4. `TIE_BREAKS`: the pool window that ends first (EDF; admission's reading,
   else the plan's `window_end`; `ENDS_NOW`, before every time, for a zero
   window and for a local or free entry with no window), then the shortest
   measured service of a job, each unknown after known. The two are kept
   apart so that their order can be swapped;
5. a stable order: the better tier, local capacity before a free provider's
   (`KIND_ORDER`: ours, so Yubaba stays first when the paid pools are
   scarce), then the entry's name.

The chain order is no preference among entries of one tier (Main 433: a model
that meets the bar is weighed equally with every other that meets it). A chain
with no tiers is still decided by its order, and admission is not asked for it.
`pick` asks admission's view (`admission.pick_view`, read-only: the concurrency
limit and the quota rule on the entry's pools, and the API route's refusal
for an `api/` entry) only for a role with tiers.
If admission gives no answer,
stderr says so and that no entry is ranked last for a refusal:

```text
pick: admission gave no answer (WHY); no entry is ranked last for a refusal
```

A refused entry that is not chosen is said as
`pick: ranked last: E (admission refuses it now: WHY)`.

**What `pick` reads.** The dashboard's refresh writes the facts of every entry
of every chain to the `plan.facts` section of its `state.json` (`pool`,
`price`, `per_merge`, the units, `surplus`, `kind`, `window_end`, and why a
figure is unmeasured), because the ledger takes about 20 s to read on
2026-10-24. `pick` reads that file
(`--dashboard-state PATH`, else `state.json` in `$DCFS_DASHBOARD_DIR`, else
`~/.cache/dcfs-dashboard/state.json`) and only for a role with tiers or with
`--explain`; any other pick touches neither the file nor, past its first
available entry, the Go meter. A file that is missing, not JSON, of another
shape, without the role, or whose plan section is `stale` (its collector failed
at the last refresh) is said on stderr as
`pick: no cost data (WHY); every entry's loss is unknown`, and the entries are
ranked by the rest of the order. Marks and the Go gate exclude entries exactly
as before. The dashboard's "which pool each role draws" panel and
`cost_model.py plan` choose with the same function, from the same facts,
without the Go gate and without admission's view.

**What it does not know yet.** The price has no reserve for deciding reviews
(step 25.128 adds it to the price in a later slice). The cost per merge is
averaged over every merged step on record, whatever its size, and a model
the ledger has not seen in a role has none. Admission's view measures no
job's service, so that tie-break never decides. A pick of a lower tier than
the best available is never silent: stderr says
`pick: stepped down from tier 0 (E, total X) to tier 1 (F, total Y)` and why.

`pick --explain` prints, after the model and the `non-deciding` lines (the
figures here are illustrative):

```text
explanation for dcfs-implementer (tier penalty 1.00 pp a tier below the best; cost data: the dashboard plan of 2026-10-24T18:49:57Z):
  max/claude-sonnet-5-5#medium: tier 0, Claude week, price 0.40, per merge 0.71 pp, cost 0.28, loss 0.28, penalty 0.00, total 0.28, window ends 2026-10-30T08:00:00Z
  opencode-go/kimi-k3: excluded (opencode-go until 2026-10-26T00:00:00Z (...))
  anthropic/claude-sonnet-5-5#medium: tier 1, paid:anthropic, price 2.27 pp/usd, per merge 2.33 usd, cost 5.28, loss 5.28, penalty 1.00, total 6.28
  chosen max/claude-sonnet-5-5#medium: lowest total 0.28 (loss 0.28 + penalty 0.00), below anthropic/claude-sonnet-5-5#medium at 6.28
```

Every entry of the chain is listed in order, with the reason when it is
excluded and `unmeasured (WHY)` for a figure it lacks; a chain with no tiers
shows `-` for the tier, penalty and total.

The tests are `//tools/agents:model_chain_test` (`CostPickTest`,
`ChainTiersTest`), `//tools/agents:pick_cost_test` and
`//tools/agents:admission_test` (`PickViewTest`).

## opencode_go

Reads the OpenCode Go usage meter: what each of the plan's
three windows (five-hour, week, month) has used, its limit and when it resets.
`dashboard.py` shows the windows, `model_chain.py pick` skips a used-up Go
entry with it, and `model_chain.py from-error` marks the provider until the
used-up window's reset when OpenCode refuses with "Go usage limit exceeded".

```bash
python3 -I tools/agents/opencode_go.py [--db PATH]
```

- It takes the `opencode` credential from OpenCode's database,
  `~/.local/share/opencode/opencode.db` (`--db`), opened read-only, and sends
  `GET https://opencode.ai/console/api/go/status` with the bearer token and
  `x-org-id` that OpenCode itself sends, and follows no redirect, since the
  headers would go with it. A credential that is not printable ASCII is an
  error that does not name it. The endpoint is undocumented: its shape and
  authentication are from the OpenCode sources
  (`anomalyco/opencode`, `packages/core/src/credential.ts` and
  `packages/core/src/plugin/provider/opencode.ts`) and three live reads on
  2026-10-24. Go's inference responses carry no
  usage headers, even on a 429, so this is the meter.
- The token and the org id are never printed, logged or stored: not in the
  output, not in an error, not in a repr. A failure is one line,
  `opencode_go: REASON`, exit 1, with the HTTP status or the transport's
  reason.
- A response of another shape (a field missing or of another type, a window
  without its reset, no Go subscription) is an error naming the field, not a
  guess. Fields it does not read may be added.
- The figures are exact (micro-cents, 1 USD = 10^8); the output shows percent
  used and the reset time.
- `testdata/opencode_go_status.json` is a response recorded on 2026-10-24 with
  the user and payment ids replaced; it has no token and no org id. The tests
  (`//tools/agents:opencode_go_test`) run the parsing on it and the credential
  on a temporary SQLite file with OpenCode's `credential` schema; the HTTP call
  is injected, so nothing in Bazel reaches the network.

## openrouter_meter

`python3 -I tools/agents/openrouter_meter.py [--db PATH] [--json]` reads
OpenRouter's own dollar balance and current UTC-day spend, not OpenCode's
cost estimate. It opens OpenCode's credential database read-only and takes
the newest active `openrouter` API key at runtime. The credential has a
redacted representation; neither it nor raw API responses enter output,
logs or files. Every failed request ends immediately, without retries;
redirects are refused rather than forwarding Authorization elsewhere.

`openrouter_meter.py --free` prints the account's `:free` requests of the
UTC day from `/key`'s `free_model_daily_requests`, as
`free  P% used  resets YYYY-MM-DDT00:00:00Z`. The counter covers every
`:free` model together: requests "recorded so far in the current UTC day"
against those "allowed per UTC day" (20 a minute, and 50 or 1,000 a day by
credits bought, per
[Limits](https://openrouter.ai/docs/api-reference/limits.md), read
2026-11-10), so the reset at the next 00:00 UTC is inferred. It reads
OpenRouter only, and refuses `--provider deepseek`. A screen chain on an
`openrouter/...:free` entry reads it as its meter, so several such chains
share the day (F840).

API contracts read on 2026-10-24:

- [Limits](https://openrouter.ai/docs/api-reference/limits) and
  [GET /api/v1/key](https://openrouter.ai/docs/api/api-reference/api-keys/get-current-key):
  `usage` is key usage in USD, `usage_daily` is current UTC-day usage,
  `limit` is nullable. A limited key's reported balance here is
  `limit - usage`, explicitly labelled **key limit**, not account credits.
- [GET /api/v1/credits](https://openrouter.ai/docs/api/api-reference/credits/get-credits):
  an unlimited key has no balance in `/key`; account balance is
  `total_credits - total_usage` from `/credits`. The docs require a
  management key for that endpoint. A 403 is a clear failure, not an
  assumed $100 balance or a fallback to OpenCode's estimate. This tool
  neither provisions a management credential nor changes the key's limit.
- [Models pricing](https://openrouter.ai/docs/api/api-reference/models/get-models):
  `pricing.completion` is a string of USD per output token. Foreman reads
  `/api/v1/models` at dispatch, matching the full model id without the
  OpenCode provider prefix or `#variant`.

Foreman gates both workers and OpenCode reviews using `openrouter/*`.
Per the accepted 25.129 brief (2026-10-24), balance **below $10** or UTC-day
spend **above $5** refuses the job, even with `--min-weekly-pct 0` or
`--deciding-review`. Output pricing **above $2/million tokens** refuses
unless that job passes `--allow-expensive`; the flag bypasses no money
gate. Equality is allowed. Missing balance or pricing fails closed. A
router the catalog prices at "-1" (`openrouter/auto`, `nvidia/switchyard`:
the routed model sets the price) has no list price, so it is left out of
the table and a job naming it is refused; the other models still load
(F836).
The anthropic/google/Cloudflare prohibitions remain unchanged.

Refusals exit 2 (4 when the balance or the day is spent: a deferred
launch; the price refusals stay 2) before branch setup or model execution
and mark availability
through `model_chain.py exhausted`: balance or unreadable meter marks
`openrouter` until cleared; daily spend marks it until the next UTC
midnight; price marks only the model until cleared, allowing cheaper
OpenRouter models in the same chain. After funding, fixing credentials or
choosing an explicit expensive override, clear the applicable mark before
asking the chain to pick again. A mark never blocks other free providers.
These are dispatch checks, not reservations: an already-running job or
concurrent jobs can overshoot the floor or daily cap.

At job end, foreman reads the balance once more and records
`cost_usd=before_balance-after_balance` with
`cost_source=openrouter balance delta` in the ledger notes. A failed final
reading records `cost_usd=unknown`, never OpenCode's figure. OpenRouter and
other OpenCode providers get separate ledger rows. The whole-job delta
lives in the first OpenRouter session's cost slot in `tokens.json`, with
zero allocated to later OpenRouter turns; this is not per-turn attribution.
Summary text names the measurement source.

**Overlap:** both runs include all spending between their readings, so
their deltas can double-count shared spending and must not be summed as
an exact account bill. Other clients using the account also contribute to
an account-credit delta. Top-ups or key limit resets can produce negative
deltas; these stay signed rather than being silently clamped to zero.
No serialization or attribution from client estimates is attempted.

The dashboard's OpenRouter row shows balance, UTC-day spend and approximate
jobs left above the $10 floor at the current mix: available dollars divided
by today's mean measured job delta. It excludes negative/unknown deltas and
reports `?` without a positive measured mean. This is balance runway, not
the separate daily allowance. Overlap makes the estimate conservative.
Normal refreshes use the latest foreman `openrouter.json` snapshot or the
last dashboard reading, labelled with its read time. `refresh --read-meters`
requests a new reading; a failed dashboard read shows no balance rather
than an old balance as current. A failed final job read keeps the initial
balance snapshot with its original read time, while ledger cost stays
unknown. Balance-less job snapshots from earlier runs are ignored.

Tests inject requests and temporary credential stores; Bazel never calls
OpenRouter. `testdata/openrouter_key.json` is the one live `/key` response
recorded on 2026-10-24, reduced in memory to the three numeric/null fields
used here. No credential or identifying key label was saved. Its unlimited
key reported $7.830716206 spent today. Credits/pricing test responses are
synthetic API-contract fixtures, not further live calls.

### DeepSeek

Run `openrouter_meter.py` with `--provider deepseek` (and the same `--db` and
`--json`) to read the prepaid balance of DeepSeek's own account (the models
`deepseek/*` of OpenCode, base URL `https://api.deepseek.com`), with the key
OpenCode holds as the `deepseek` credential (`read_credential` takes the
integration id; the OpenRouter reader asks for `openrouter`). It has the same
hygiene as the OpenRouter reader: no redirects, a 15 s timeout, no retries, and
errors that quote neither the response nor the key.

Docs read 2026-10-26:

- [GET /user/balance](https://api-docs.deepseek.com/api/get-user-balance):
  header `Authorization: Bearer KEY`; the 200 JSON has `is_available` (a
  bool) and `balance_infos`, one entry per currency (`CNY` or `USD`) with
  `total_balance`, `granted_balance` and `topped_up_balance`, the amounts
  strings (`"50.00"`). The balance is the USD entry's
  `total_balance`. No USD entry, a non-numeric, non-finite or negative amount,
  or `is_available` false is an error (the dispatch is refused), never an
  invented balance.
- [Models and pricing](https://api-docs.deepseek.com/quick_start/pricing):
  `deepseek-v4-pro`, dollars per million tokens, off-peak / peak: input cache
  hit 0.022 / 0.044, cache miss 0.66 / 1.32, output 1.98 / 3.96. "Off-peak
  rates are half of the peak rates. Peak hours are 01:00 - 04:00 and
  06:00 - 10:00 UTC, Monday through Friday, excluding Chinese public holidays."
  The holiday calendar is not knowable here, so every weekday hour in those
  windows counts as peak: an estimate can only be too high.

`deepseek_prices(when)` is the table in force at a time and
`deepseek_job_cost(job, when, duration_s)` an upper bound in dollars for a job
of cache-hit, cache-miss and output tokens, priced at the peak rates when any
hour of `[when, when + duration_s]` is a peak hour. The job sizes are not
estimated: they are the largest figures among the ledger's `deepseek-v4-pro`
rows (a read-only job, from `11f50b67` and `dbc68e24`: 389,064 input,
22,277 output, 3,961,600 cache-read tokens, under 600 s; an orchestrated
worker, the one row `c8105bef`: 537,598, 118,190 and 71,221,248 tokens, 6338 s).
An input figure of the ledger is the cache-miss count and a cache-read figure
the cache-hit count.

**Foreman.** Before it starts any job whose worker, or whose orchestrated
review model, is `deepseek/*`, foreman reads the balance and refuses (nothing
started, `deepseek` marked unavailable until cleared so `model_chain.py pick`
passes over it) when the balance is below the job's bound at the current time
(exit 4, a deferred launch) or the meter cannot be read (exit 2).
`--deciding-review` and `--min-weekly-pct 0` do not bypass this gate. A mark
on the provider is the same mechanism as OpenRouter's,
`model_chain.Availability.blocking` matches any provider name, and
`[providers] deepseek = "paid"` is the kind (a provider not listed is `paid`
already). After funding, clear the mark (`model_chain.py clear deepseek`).
After the run foreman reads the balance again and records `before - after` as
the first deepseek session's cost, with
`cost_source=deepseek balance delta; overlapping runs include shared spending`
in the ledger notes, `deepseek.json` in the run directory and the summary line
naming it. A failed final reading
records `cost_usd=unknown`. As for OpenRouter, the delta includes every job
that spent in between, so two overlapping runs must not be summed; and the
dispatch check is not a reservation.

Tests inject the HTTP call and temporary credential stores
(`//tools/agents:foreman_test`, `//tools/agents:dashboard_test`); Bazel never
calls DeepSeek.

## codex_meter

Reads the ChatGPT Plus usage meter (plan step 25.142, follow-up F76): the plan's
five-hour and weekly windows, each with the percent used and its reset, plus the
plan, whether use is allowed and whether a limit is reached. OpenCode shows no
such meter for the `openai/*` models. The dashboard records it in
`quota.json`; foreman refuses and `model_chain.py` skips a used-up `openai/*`
model with it (F201, "ChatGPT Plus guard" under foreman). The reserve gate
(25.128) is not wired to it.

```bash
python3 -I tools/agents/codex_meter.py [--db PATH] [--json | --reset]
```

- It takes the active `openai` credential from OpenCode's database,
  `~/.local/share/opencode/opencode.db` (`--db`), opened read-only, and sends
  `GET https://chatgpt.com/backend-api/wham/usage` with the bearer token,
  `ChatGPT-Account-Id` (the credential's `metadata.accountID`) and the user
  agent `codex-cli`, and follows no redirect, since the headers would go with
  it. The request is a plain GET: it makes no model call and spends no quota.
  The endpoint, headers and payload are the ones the Codex client reads for
  `/status` (`openai/codex`, in `codex-rs/backend-client/src/client/`
  the file `rate_limit_resets.rs` and in `codex-rs/backend-client/src/` the
  file `client.rs`, and the OpenAPI models in
  `codex-rs/codex-backend-openapi-models/src/models/`), and one live read on
  2026-10-24.
- Only a credential made by OpenCode's `chatgpt-headless` or `chatgpt-browser`
  login works. The `chatgpt-token-sharing` login sends its token to
  `api.openai.com/v1`, holds no account id, and got HTTP 401 from this
  endpoint; `api.openai.com/v1/models` and `/v1/responses` returned no usage
  headers or events for it (2026-10-24), so it has no meter. That credential
  is an error naming its method and the fix.
- The token and the account id are never printed, logged or stored: not in the
  output, not in an error, not in a repr. A failure is one line,
  `codex_meter: REASON`, exit 1, with the HTTP status or the transport's reason.
- An expired token (the credential's `expires`, milliseconds) is an error
  naming when it expired, and no request is made. The tool never refreshes
  it: OpenCode owns the refresh token, and refreshing twice would invalidate
  the one it holds. A 401 with an unexpired token says chatgpt.com refused it.
- A response of another shape (a field missing or of another type, a missing
  window) is an error naming the field, not a guess. Fields it does not read
  may be added.
- The output is the plan line and a line per window,
  `five-hour   6.0% used  resets 2026-10-24T23:24:24Z`; `--json` prints one
  object, `plan_type`, `allowed`, `limit_reached` and `windows` keyed
  `primary` (five-hour) and `secondary` (week), each with `label`,
  `used_percent`, `window_seconds` and `resets_at`. `read_status`,
  `format_windows` and `main` have the signatures `opencode_go.py`'s have, with
  an added `now` (seconds since the epoch) for the expiry check.
- `--reset` prints only the time the windows that are used up reset (the later
  one), `2026-10-31T18:24:24Z`, for a caller that wants a time to wait for. It
  exits 1 with `codex_meter: no window is used up` when none is, and as a
  failed read does otherwise.
- `testdata/codex_wham_usage.json` is a response recorded on 2026-10-24 with
  the user id, account id, email and credit balance replaced; it has no token.
  The tests (`//tools/agents:codex_meter_test`) run the parsing on it and the
  credential on a temporary SQLite file with OpenCode's `credential` schema;
  the HTTP call is injected, so nothing in Bazel reaches the network.

`pools.toml` names the ChatGPT Plus rows with `meter = "codex"` and `reading`
the row (`ChatGPT Plus week`, `ChatGPT Plus five-hour`). They come from
`codex_meter.py --json` (`parse_codex_usage`) through the quota record
(`dashboard_lanes.py quota`); `refresh --read-meters` reads only `claude_usage`
and `agy` live. The subscription is one account: foreman's `CodexGate` and
`model_chain.CODEX_PROVIDER = "openai"` meter every `openai/*` model, the
`codex` backend and OpenCode's `openai/*` routes alike, on this one meter, so
no route draws it unmetered. The week row has `providers = ["openai"]`, so
admission also gates every `openai/*` job on that row's reading, a second gate
beside `CodexGate`, not a second count: a quota record older than a day
refuses `openai/*` jobs until `quota` records a fresh one.

## citation_screen

A model screens cited lines against their comments (plan step 25.106). 25.45's
checker shows that a cited kernel line exists, not that it says what the
comment claims; this tool pairs each comment's claim with the cited lines and
asks the first model of the dcfs-reviewer chain one closed question per pair,
then the same model to confirm each doubt. The small local model (Qwen 3.5 9B
on totoro, `OPENCODE.local.md`, "Totoro") can screen first instead, with
`--model totoro/qwen3.5-9b`. What the runs found, and why the chain model alone
is the default, is `docs/plan/notes/citation-screen-2026-10-24.md`.

```bash
python3 -I tools/agents/citation_screen.py COMMAND ...
```

- `pairs` lists the pairs as JSON lines and, on stderr, how many it made and
  how many citations it skipped, by reason. Its arguments are `--repo DIR`
  (the checkout), `--kernel-tree DIR`, `--kernel-version V`, `--man-dir DIR`,
  `--output FILE` and the files or directories to scan. A comment is a `//`
  block in C/C++ or a `#` block in Python, shell and Bazel files. It cites a
  kernel line as `path:LINE` or `path:FIRST-LAST` with a version tag such as
  `v7.3-rc7` in the same block (the nearest tag counts; a tie goes to the
  later one), a repository line as the same with a top-level directory of this
  repository, and a man page as `name(2) NOTES` or as `name(2)` followed by
  `section "Heading"`. The claim is the sentence that holds the citation and
  the one before it. `--kernel-tree` is a git tree (any tag it has is served,
  with `git show TAG:path`) or a plain source tree of `--kernel-version`.
  Skipped, and counted: a kernel path with no version, a tag the tree lacks, a
  file or line the source lacks, a man page or section that is not installed,
  and no kernel tree given.
- `screen` takes the arguments of `pairs` and also `--confirm-model` (default:
  the first line of
  `python3 -I tools/agents/model_chain.py pick dcfs-reviewer`), `--model` (the
  screening model; default: the confirming model, so one model screens and
  confirms, and with none available the command stops) and `--output`
  (required; one result per line, written as each is made; `--resume` skips
  what the file holds and adds to it). Each prompt is closed-book and gets the
  claim and the numbered cited lines (3 before and 8 after, at most 40), and
  ends with `/no_think`, Qwen's switch for its thinking. The answer is two
  lines: `supports`, `does not` or `cannot tell`, then a reason. The parse is
  strict: anything else, a timeout or an error is `cannot tell`.
  `--transport http` (the default; it matters only for `--model totoro/...`)
  calls totoro's llama.cpp endpoint (the URL and key file are the `totoro`
  provider of `~/.config/opencode/opencode.json`) with a limit of 300 tokens
  and `enable_thinking` off. `--transport opencode` runs
  `opencode run --format json --agent closed-book` from `/tmp/opencode/cli`
  (`OPENCODE.local.md`, "CLI runs"), which sets no token limit, and on a
  timeout interrupts the session. Both have a 10-minute limit.
  The confirming model is always called through opencode. Every answer but
  `supports` goes to the confirming model, which answers `confirmed` (the lines
  do not support the claim) or `rejected`; a model error there is
  `unavailable`, and anything else `unclear`.
- `--labels FILE` replaces the paths with labelled citations (JSON lines of
  the pair's fields without the lines, plus `label` `right` or `wrong` and
  `label_source`), which `screen` fetches and runs.
- `seed FILE --shift N --swap M --output OUT` makes wrong labelled citations
  from the right ones of FILE: the first N with their lines moved 137 (up
  when the line is past 137), the next M with the claim of the next one.
- `score RESULTS` prints, for labelled results, the hits, misses and false
  alarms of the screen (every answer but `supports` counts as flagged) and of
  the confirmed answers.

The tests (`//tools/agents:citation_screen_test`) run on fixtures and fake
models; model calls do not run in Bazel. A run that is cut short leaves its
finished results in the output file.

## research_check

Checks the citations of a research note before a fact-checker reads it (plan
step 25.125, follow-up F47; the rule is
`docs/rules/process/research-notes-fact-checked.md`).

```bash
python3 -I tools/agents/research_check.py NOTE [--repo DIR]
```

It prints one line per failed citation, `NOTE:LINE: what`, and exits 1 if any
failed (2 on a usage error). `--repo` is the checkout (default: the current
directory); the tracked files are `git ls-files` of it. A note is read in
items: a list item, a table row, a heading or a paragraph (fenced blocks are
skipped). In each item:

- each URL (an `http://` or `https://` string, cut before white space, quotes,
  brackets, a `)` with no `(` in the URL, and trailing punctuation) is fetched
  once per note and must answer with a 2xx status. A fetch has a 30-second
  timeout on each blocking socket operation (`FETCH_TIMEOUT_SECONDS`; a remote
  server cannot signal that it is stuck, and the timeout is not a limit on the
  whole fetch: a server that trickles bytes is bounded by the size limit, not
  by time, which is accepted for an attended tool run on URLs already
  fetched), reads at most 2 MB, and is not retried: a fetch with no answer is
  a failed citation. See "Measured" below for the two numbers.
- an arXiv id (`arXiv:2502.20204` or an `arxiv.org/abs`, `pdf`, `html` or
  `e-print` URL) whose title the note gives, in double quotes just before the
  id (`"Attention Is All You Need" ([arXiv:1706.03762](URL))`), is looked up on
  `https://arxiv.org/abs/ID`, whose `<title>` is `[ID] Title`. The titles must
  agree after case and white space are folded. An id with no quoted title is
  not title-checked; its URL is still fetched.
- each number the item quotes is on one of the pages the item cites. A number
  counts if it has a decimal point, a `%`, or three or more digits. Not
  counted: a year (four digits, 1900 to 2099, written without a comma, right
  after `in`, `since`, `until`, `till`, `before`, `after`, `during`, `from`,
  `circa`, a month name, an opening bracket or `al.,`: `in 2026`, `(2019)`;
  `1950 rows` and `2,000 samples` are quoted), numbers in URLs, in `path:line`
  citations (so write a line range with its directory, `docs/a.md:3-9`, not
  `a.md:3-9`), in `arXiv:` ids, version tags such as `v7.3-rc7` and dates
  such as `2026-10-24`. A number matches whole (`57.4` is not in `157.45`),
  with thousands separators and `%` dropped; a page is its text without
  scripts, styles and tags. An item with the word `UNVERIFIED` is skipped for
  numbers, and so is one whose URLs all failed (they are reported already).
- each repository citation (`citation_screen.repo_citations`: `path:LINE` or
  `path:FIRST-LAST` under a top-level directory of this repository) names a
  tracked file with that line.

Fetched text is only compared with strings: nothing in it is run or followed.

Measured (2026-10-24, from this machine, with curl's `-w` variables
`size_download` and `time_total`): the 133 distinct URLs of the notes under
`docs/plan/notes/` (the tool's own fetch, a GET). An arXiv abstract page
(`https://arxiv.org/abs/2310.06770`): 43,179 bytes in 0.11 to 0.20 s over
five runs. The largest page, `https://docs.anthropic.com/en/api/rate-limits`:
about 707,000 bytes in 0.64 to 0.84 s over five runs (1.1 s once). The slowest
answer of any of the 133 was 1.5 s (a MongoDB blog post); one URL
(`https://discuss.tlapl.us/msg05484.html`) gave no answer in 30 s. The larger
downloads the notes cite are not pages: a PDF of 820,006 bytes in 0.18 to
0.33 s, arXiv e-prints of 0.7 and 1.2 MB, a release tarball of 6 MB. The
choices: the timeout is 30 s, 20 times the slowest answer; the size limit is
2,000,000 bytes, 2.8 times the largest page (a download is cut, as only the
status and a string search are used).

The tests (`//tools/agents:research_check_test`) inject the fetcher and make
no network request.

## screen_driver

Runs a model screen (F816): one blind deciding review per unit of a keyed
corpus, for `slice_score` to score.

```sh
bazel run //tools/agents:screen_driver -- ENTRY TAG [UNIT...] \
    --corpus C --narrow-map C/narrow/map.tsv --runs RUNS [--flags FLAGS]
```

The corpus is kept outside the repository with its keys. `C/CORPUS.tsv` has
the columns `id label key base tip patch source`, and `patch` is a one-line
mutant under `C`, or empty for a clean unit. The narrow map's lines are
`unit<TAB>slice`, and `prompt-SLICE.md` beside it is the brief, with
`@BASE@` and `@TIP@` filled in.

Relative paths are taken from the directory `bazel run` was called in.

Each unit is exported with `git archive` from the top of `--repo`'s checkout
(`--repo` defaults to the checkout `bazel run` started in) into a fresh
directory `TREES/TAG-UNIT-XXXXXXXX`. `--trees` defaults to
`~/.cache/dcfs/screen-trees`. It must lie strictly below HOME and outside
`RUNS`, also through a link; HOME must be absolute and not resolve to `/`.
`screen_driver_test.py:ArgsTest` pins these argument refusals (F819). Outside
HOME and `/tmp` the sandbox's host-root bind shows every tree, so a tree outside
HOME is refused; the sandbox also hides `/tmp`, but the check asks only for
HOME. Inside `RUNS`, one directory up from a tree would hold its twin's
answer. The lane sandbox
(`lane_sandbox.cc:BuildBwrapArgv`) mounts an empty tmpfs over HOME and `/tmp`
and binds only the lane, the run's output and its listed HOME directories,
so a worker in it does not see the default TREES at all. Keep custom TREES
outside those listed directories: being below HOME alone does not hide a
directory explicitly bound back in. A run with no lane sandbox still shows
the worker every tree; random names and the outside-lane audit are not access
controls. A crashed run's
tree is removed once its unit is claimed again, after its `RUNS/TAG/UNIT` has
been removed by hand. So a tag names one `RUNS` for one `TREES`: two drivers of
one tag on two `RUNS` would each claim the unit and remove each other's live
tree. The unit's mutant is applied first, in a scratch object directory with the
source's objects as an alternate. The tree is committed as a repository of one
commit, with TIP's message and author and no parent, and foreman reviews it as
its lane. So a screen holds no lane, moves no checkout and writes nothing into
the source. Review rows go on the step's own branch, so the rows that BASE..TIP
adds name the change's own findings. The review ledger
(docs/plan/review-findings/, or the single docs/plan/review-findings.tsv of
before F854) is removed, in the tree and in the commit, and the diff leaves it
out. The diff from merge-base(BASE, TIP), the commit list and the messages are
in the tree's `.screen/`. The tree is removed when the unit ends, or when its
snapshot fails. Only then is `RUNS/TAG/UNIT/snapshot.txt` written, with the
commits the tree was built from and its patch.

A unit is claimed by creating its directory, so several drivers can share
one queue, and a directory that exists is never taken again.

Before each unit, the guards for the entry's provider are checked, and the
first one that refuses stops the run:

- `model_chain` has marked the entry or its provider exhausted.
- `deepseek/`: the batch has spent `--balance-cap` dollars counted from
  `--balance-start`, or the balance is under $0.50.
- `cloudflare-workers-ai/`: the daily use has reached `--cf-stop-pct`.
- `agy/`: the Gemini five-hour window has under 40% left.
- `openai/`: the five-hour use is past `--codex-5h-stop`, or the week has
  reached `--codex-week-stop`.
- `max/`: the run has used `--max-share` points of the week, or the week has
  reached the account ceiling that the `--max-line` script prints.

A launch that foreman refused is kept as `UNIT.quota-fail-N`, unscored, and it
stops the run. Refusals are quota, or any other "not starting". foreman appends
each attempt to `run.log`, and a deferral writes its own "not starting" line, so
only the lines after the last `foreman: deferred as` line are read. A launch
that never started (no `launched PID;` line) is kept the same way as
`UNIT.launch-fail-N`; see its `launch.log`. A run whose worker failed (an error
event in `worker.jsonl`) or wrote nothing, with no answer (no line of
`review_findings.read_review`'s grammar; a refused review is an answer, F903),
is no answer, never a miss: it is kept as `UNIT.no-answer-N`, unscored, and it
stops the run too. For an opencode entry, a model that `opencode models` does
not list is refused before each unit; opencode would answer `provider.no-route`
for every one. After each answered unit:

- `outside-lane.txt` lists the absolute paths the worker named outside its
  tree, normalized so that `TREE/../x` counts as outside.
- `records-read.txt` lists any review records, notes or keys it named.

`--wake SESSION` tells a foreman session when the run ends.

A result names the model's identity, never its family alone (russ, 2026-11-11,
Main msgs 693 and 694):
`ENTRY [SIZE; precision P; context C; effort E; route R]`, where SIZE is
`N dense` or `N total, M active`. A route matters only through what it decides,
so the identity holds the serving variables that change the output: the
precision or quantization as served, the context limit the route enforces, and
the reasoning-effort setting with how it maps to the model's own. The route is
only the label of where it ran. The identity comes from
`config/model_identity.tsv`, in the `--tools` checkout, one row per entry, with
the columns `entry total active size_source precision precision_source` and
`context context_source effort effort_source route`. `active` is `dense` for a
dense model. Each value cites its source in the column beside it: the provider's
model or endpoint page, OpenRouter's per-provider quantization field, the model
card or, for Yubaba, the GGUF header and `/props`. A value nobody publishes is
`unknown`, never a guess, and `undisclosed` is refused. A model served two ways
is two entries. A start whose entry has no row, two rows, or a blank or
`undisclosed` field, is refused (exit 2) before any unit is claimed. A resume
goes on and names the identity as off the record. The start writes
`identity: ...` to `run.log`. The stop-now line and the `--wake` notice
`screen_driver ended (TAG, IDENTITY, RESULT): see RUN_LOG` name it too (F862,
F864).

`--chain --keys KEYS` keeps one unit in flight and returns at once (F832).
The driver records its arguments in `RUNS/TAG.chain.json`, claims and builds
the next unit, saves it there and launches it detached. The unit's foreman
runs `screen_driver.py --resume RUNS/TAG.chain.json` as its `--wake-cmd`
when it ends. The resume finishes the unit as above, links the tag's real,
clean and unsure units into `RUNS/TAG-clean-SLICE/`, and asks
`slice_score --stop-now`. A stop, or no answer, ends the chain; otherwise it
queues the next unit. foreman `--detach` exits 0 once its detached run is
launched, and that run checks the pool. A full pool defers the launch there,
and foreman wakes the driver with `STEP finished: deferred: WHY`; the resume
leaves the unit in flight, with its tree, until the deferred launch runs it
and wakes the driver again. While another launch waits deferred on the
entry's pool, the driver writes the unit's deferred launch itself, behind
it, without running foreman: a pool that freed between two sweeps would
otherwise admit the unit first. A deferred launch that ends without starting
(cancelled, or its entry gone from the chains), or whose re-run found its
record cancelled ("the deferred launch ID was cancelled; not starting."), is a
wait, not a failure (F861): the unit is kept as `UNIT.deferral-ended-N`,
unscored, the chain pauses, and a start runs the unit again. One that cannot
start (a script gone) is a launch that failed: `UNIT.launch-fail-N`, and the
chain stops. A wake from a run of another step is ignored. One unit at a
time is the point:
`deferred_launch.py` starts records oldest first, so a queue of every unit
would stand ahead of each launch made after it. A second start while a unit
is in flight is refused as busy. `--wake` is told when the chain ends. The
tests are `//tools/agents:screen_driver_test`.

A unit whose last attempt hit a provider's daily limit (Workers AI's "used up
your daily free allocation", OpenCode's "Free usage limit reached") or its
plan's quota (OpenCode's `provider.quota`: MiniMax's Token Plan, as on
2026-11-11, F860, Go and ChatGPT Plus; and agy's spent quota) runs again after
the reset (F835). Its run is kept as `UNIT.daily-limit-N` or
`UNIT.quota-limit-N`, the entry is marked exhausted (`model_chain.py exhausted`)
until the reset of the window the provider's meter shows used up
(`cloudflare_meter.py`), and a daily limit with no meter
or no reading until the next UTC midnight, and the unit is filed as a deferred
launch, which the sweep starts once admission admits it. When the Workers AI
meter shows room, the refusal is stale (Workers AI refused while its
meter read 0% on 2026-11-11; F848), and the driver marks nothing; nor does it
for a quota no meter of its reads (Go, ChatGPT Plus, agy; and MiniMax's, whose
meter F1234 deleted with the plan). Foreman's
`from-error` marks nothing on a stale Workers AI refusal, but marks Go and
ChatGPT Plus to their meter's reset (the week's, when the meter shows room) and
agy to the reset its refusal names; it does not know MiniMax's refusal. If the
re-run is refused with nothing held either, the driver marks the entry until the
meter's reset, or, with no reading, stops the chain, so that the sweep does not
re-run the unit into the same refusal every round. For a
`cloudflare-workers-ai/` entry the driver reads `cloudflare_meter.py` before and
after each unit: a unit's cost is the rise, and the next unit starts only when
the day's rest covers the largest of the last three costs. Otherwise the entry
is marked until the meter's reset and the unit waits as a deferred launch, so a
unit is unlikely to die partway; the cost is an estimate, and a unit that hits
the limit anyway takes the daily-limit path. A meter that gives no reading
starts nothing. A chain does not stop on the entry's exhausted mark or on the
Workers AI day's percentage: foreman's admission defers the unit until then.

## slice_score

Scores a model's narrow screen runs (F577: review slices tests, errors, facts,
evidence) against a key: for each slice, whether the model's findings name the
keyed defects, and whether it raises false alarms on slice-clean units.

```bash
bazel run //tools/agents:slice_score -- KEYS RUNS TAG...
```

KEYS is a TSV (`unit slice kind file_re text_re note`), kept outside the
repository with the screen corpus so that no model under screen can read it. Its
`kind` is `pos` (a keyed defect for the slice), `real` (a clean unit re-keyed
with a defect), `clean` or `unsure` (counts nowhere). The run of a `pos` unit is
`RUNS/TAG/<unit>/worker.out`. The others are under `RUNS/TAG-clean-<slice>/`. An
answer is a review in `review_findings.read_review`'s grammar (F903): findings,
`file:line | what | fix` (a bare path where there is no line), each of which
blocks; remarks, `remark | file:line | text`, which do not; or the line `none`.
Indented lines continue the line before. A grade as a first field refuses the
review, as does a VERDICT line: a grade word (`blocker`, `must`, `should`,
`nit`, `blocking`, `non-blocking`, a severity scale's `high` or `minor`;
`review_findings.GRADES` lists them all) or a label in capitals before a path
(`P1 | a.py:3`); `read_review` returns a `Refused` for it. On a positive a
refused review is a miss, counted apart as `refused_reviews`; on a clean
unit it leaves the unit unanswered, as does an answer with no review
(`docs/rules/process/every-finding-blocks.md`). The verdict is derived:
MERGE exactly when the review has no finding. A hit needs a finding whose
file matches `file_re` and whose second or third field matches `text_re`; a
remark, or a mention outside a finding, does not count. A
clean unit with a finding is an alarm, and its findings go to stderr for a
person to adjudicate. The output is one TSV row per tag and slice: hits,
positives, `recall_lo`, alarms, cleans, `alarm_hi` (exact one-sided
Clopper-Pearson 95% bounds), the positive units whose derived verdict is FIX,
the unanswered units and the refused reviews (`refused_reviews`, apart from
`status`'s "refused", a model under the bar). The bar the bounds are read
against is `docs/plan/notes/slice-screen-bar-2026-11-06.md`.

With `--write TABLE`, `--entry ENTRY`, `--corpus C`, `--measured DATE`,
`--evidence NOTE` and one tag, it writes those rows into the table land reads,
`docs/plan/slice-screen.tsv` (format agreed with Fagan, 2026-11-06), instead of
printing them. A row is one model and slice: the model is the chain entry with
each run of characters outside `[A-Za-z0-9._-]` turned into one `-`
(`yubaba/qwen3.8-27b#medium` is `yubaba-qwen3.8-27b-medium`), and a new row
replaces the old row of its model and slice in place. Its `status` is `deciding`
when `recall_lo` is at least 0.81 and the slice's clean answers, at least one,
raised at most `alarm_bar` alarms (0: the bar note's loose twin bar), `advisory`
when the model found at least one keyed defect, and `refused` otherwise. The
note's floor, no rule missed on all three of its forms, is not checked: the keys
hold one form per defect. A table with other columns is refused and left as it
was. Each row names its `scorer`, `scorer_digest`: one sha256 over those of
`slice_score.py` and `review_findings.py`, since the grammar decides a score as
much as the rule. judge refuses a table whose rows do not all name main's
("slice-screen.tsv is stale: rerun slice_score --write", F872), so a rule change
cannot leave a stale status deciding.

```sh
bazel run //tools/agents:slice_score -- KEYS RUNS c2n-gemini-4-argon-high \
    --write $PWD/docs/plan/slice-screen.tsv --entry agy/gemini-4-argon-high \
    --corpus C2n-2026-11-06 --measured 2026-11-06 --evidence NOTE
```

With `--stop-now`, it gives the early-failure rule's answer instead (F820). It
prints one row per tag and slice, `model slice answer why`, and exits 3 when any
row says `stop`, so a screen driver stops a model by program. A screen stops
once even every open positive caught would leave `recall_lo` under 0.81; an open
positive is a unit not yet run, or run with no review; a refused review is a
miss. With 41 positives, for example, four misses stop (37 of 41 proves 0.7905)
and three do not (38 of 41 proves 0.822). A screen also stops once it has more
false alarms than `alarm_bar` allows, counting only those a person confirmed in
`--confirmed TSV` (`TAG<TAB>SLICE<TAB>UNIT` per line: a unit can be clean in
more than one slice, and a ruling holds for its slice only). An alarm not yet
adjudicated is listed as one to adjudicate and does not stop the screen, since a
clean twin often holds a real defect ("What C2 showed" in
`docs/plan/notes/slice-screen-bar-2026-11-06.md`). A stop is history, never a
verdict kept (F872): `screen_driver` logs it as
`stop-now after UNIT: ENTRY [...] (scorer HASH): WHY; chain stopped`, HASH the
first 12 hex digits of `scorer_digest`, read before the run (a scorer that
cannot be read is no answer). The stop's WHY names each slice whose stdout row
says stop, `SLICE: WHY`, joined by `; `. Nothing refuses a later start: it runs
its next unit and asks the scorer of that day, over every answer kept, so a rule
change reaches every past run.

It gives no answer, and exits 1, when there is nothing to answer from:

- keys with no rows;
- a tag with no runs, where a misspelled tag would count every unit open;
- a `--confirmed` file that cannot be read, or a line of it that is not
  `TAG<TAB>SLICE<TAB>UNIT` with no empty cell, names a unit that is not a
  clean unit of that slice in the keys, or names a tag with no runs;
- a runs directory that cannot be read.

`--stop-now` takes none of the table's flags, and `--confirmed` takes
`--stop-now`.

The tests are `//tools/agents:slice_score_test`.

## site_edit

Lists the sites of a rule that a mechanical edit fixes (plan steps 25.97,
25.97b and 25.97c). The agent that edits a file gets the file's sites from
here, decides each one and edits the file itself: the decision fully
specifies the edit, so a smaller model applying it saved no tokens and added
a way to break the build (russ, 2026-10-24, in 25.97c). The usual checks
follow the edit (the build, the file's tests, a style review).

```bash
python3 -I tools/agents/site_edit.py [--workspace DIR] [--execroot DIR] sites
```

A site is one finding of a rule. The only rule today is `magic-numbers`
(step 25.72): the findings of `cppcoreguidelines-avoid-magic-numbers` with
`IgnoredIntegerValues` 0;1;2, one literal each.

- `sites [--rule R] PATH...` prints one JSON line per site: `rule`, `file`,
  `line`, `column`, `literal`, `function` (its name), `first_line`,
  `last_line` and `text` (the function's lines). A PATH is a `.cc` file, a
  header, or a directory (the `.cc` files `git ls-files` lists under it). The
  sites are read from the pinned clang-tidy's report, run with the build's own
  flags (the style aspect's `.flags.txt`, as `tools/style_fix.py` does), and
  each function is the range of the `function` matcher of
  `tools/style_matchers/00_functions.query`, which clang-query prints. Nothing
  here parses C++ or matches code with a regular expression. A literal the
  source does not hold at the reported column, a file clang cannot parse
  completely and a `.cc` file with no flags file are problems: each is named
  on stderr, the other sites are still printed, and the exit code is 1. A
  header is scanned through the `.cc` files that include it (a site seen from
  several is listed once); name a header-only header to scan it alone. A site
  outside any function (a member initializer, a file-scope array) has
  `function` null and no text.

Before the first `sites` of a checkout, the execution root must hold the
external repositories the flags point at (abseil and the rest, as
`external/abseil-cpp+`). Bazel fills it only for actions it executes locally,
so a sandboxed or cached build leaves it bare and clang-tidy reports a missing
include. A build that executes the style actions without the sandbox fills it
(the changed environment forces the actions to run):

```bash
bazel build --spawn_strategy=local --action_env=SITE_EDIT=1 //bench:style_findings
```

The tests are `//tools/agents:site_edit_test`. They use fakes for clang-tidy,
clang-query and git; no clang-tidy runs there.

## wake_orchestrator

`python3 -I tools/agents/wake_orchestrator.py MESSAGE` wakes whichever
orchestrator is current.
Cron calls it through `~/.config/dcfs/wake-orchestrator.sh`, a two-line
wrapper outside the repository that sets `PATH` (cron's has neither `claude`
nor `opencode`), changes into the main checkout and execs the tool.

The orchestrator is named by a one-line switch file,
`~/.config/dcfs/orchestrator` (or `$DCFS_ORCHESTRATOR_FILE`):

```
claude-code Dircachefs Main
opencode ses_0123abcd
```

- `claude-code <session name>`: a headless `claude -p --model haiku` with
  ListAgents and SendMessage delivers MESSAGE to the named session. The
  prompt goes on stdin, because `--allowedTools` takes several values and
  swallowed a prompt given as an argument. A line that is exactly
  `WAKE-SENT`, with exit 0, is success.
- `opencode <session id>`: `opencode run --session <id> "<message>"`.

When you switch orchestrators, edit the switch file; nothing else changes.

A `claude` or `agy` dispatcher route whose session has a state file beside the
log (`foreman-N.session.json` with the same `session` id) is never resumed by
the wake: the notice goes through `foreman_session.py STATE MESSAGE`, which
queues it and starts a drainer only while it holds the session lock. Resumed
by the wake, a run that ended beside a drainer's turn gave two live agents on
one session file (Knuth, 2026-11-05, F539). `DCFS_DISPATCHER_STATE`, when
set (a foreman session sets it), names that state file; otherwise the wake
looks for one beside the log. Still lockless (the model's `wakeNoLock` is
live there): a route with no state file, resumed as before, and a
`claude --resume ID` or an `agy --conversation ID` run by hand on a foreman
session. A notice can reach the session twice, when the wake dies after the
send and before it deletes its `pending` file; it can repeat and must not be
lost.

`DCFS_DISPATCHER` (a line in the same two forms) overrides the switch file:
foreman sets it for the runs a foreman session launches ("Foreman sessions",
above), so their end goes to that session. A malformed value is an error;
the switch file is not used instead. A notice that fails to reach a
`DCFS_DISPATCHER` route is kept in a `pending` directory beside the log (one
file per route, a JSON string per line) and is delivered first, in order,
with the next notice to that route.

Without `DCFS_DISPATCHER` the message goes to Main's inbox (F972, Main 657:
"do as foremen's inboxes already do"), as `tell.py Main` sends it
(`main_inbox.py`): it is queued in `main.inbox/` beside the log, one file per
message (`inbox.py`, the writer foreman sessions use), and the call exits 0
once it is queued, 1 when it could not be. If no drainer holds `main.lock`,
the call starts one first, detached and never waited on:
`wake_orchestrator.py --drain-fd FD --log LOG`, main's copy, holding the
lock, its output in `main.drain.log` beside `main.inbox/` and its
environment without the sender's own variables (`inbox.SENDER_ONLY`, as a
foreman's drainer). The drainer sends every queued message, oldest first,
as one batch through the switch file's route, and deletes them once the
route succeeds.
A failure, a switch file that is missing or malformed included, leaves them,
is logged, releases the lock and ends the drainer; the next message or the
sweep starts another. After an empty listing the drainer releases the lock
and lists the inbox once more, and takes the lock again if a message came
while it ran (the race with a new message), as a foreman's drainer does. The
send has no bound: the drainer waits on its own child. A send that never
ends never blocks a sender, but its drainer holds the lock and so Main's
inbox: no later message is delivered until the drainer is killed. Killing
it frees the flock, and the next sweep starts a new drainer; F1127 is to
show such a drainer on the liveness panel. The retry of a
failed batch is the sweep: `dashboard_lanes.py sweep-deferred` runs
`tell.py Main` without a message when Main's inbox has messages, in a unit
of its own (`start_sweep`), and that call starts a drainer if none holds the
lock. Delivery is at least once: a drainer that dies after its send and
before the delete leaves the batch for the next. The model is
`formal/main_inbox.tla`: `NoLoss`, `PerSenderFifo`, `Delivered` and
`SendReturns`; its bugs are `waitOnWake` (a sender that waits on the send),
`noRelist`, `dropOnFail` and `noRetry`.

If a delivery fails, or the switch file is missing or malformed, the tool
starts nothing else (a second orchestrator could collide with the real one).
A dispatcher route's failure is printed to stderr with exit status 1; the
drainer's is in the log. Every delivery appends
a line with a timestamp, the route, the message and the outcome to
`~/.cache/dcfs/wake-orchestrator.log`. The tests are
`//tools/agents:wake_orchestrator_test`, with an injected runner; no real
`claude` or `opencode` runs there.

## cron_install

`python3 -I tools/agents/cron_install.py [--dry-run | --check]` installs
`tools/agents/cron.tsv`, the jobs dcfs runs from cron, into the user's
crontab. A row is NAME, a five-field SCHEDULE, COMMAND (run from the
repository root, so it names `tools/...` paths) and LOG (a file name under
`~/.cache/dcfs`), separated by tabs. Each row becomes one line that `cd`s
into the checkout, sets a `PATH` with `~/.local/bin` and
`~/.npm-packages/bin` (cron's lacks `claude` and `opencode`), appends output
to the log and ends in the marker `# dcfs-cron: NAME`. The tool owns the
lines that end in that marker and no others: it replaces each where it
stands, drops those whose NAME left the table, appends new rows and keeps
every other line, so lines appended later do not make `--check` fail.
`crontab -l` exits 1 for any error, so only its "no crontab for USER"
message counts as an empty crontab; any other failure stops the run. Before
it replaces a crontab that has content, it saves the old one to
`~/.cache/dcfs/crontab.before-STAMP` and prints the path, and it writes
nothing if the crontab changed since it read it. If an unmarked line already
runs a table command (the script and its first argument), it refuses and
names that line; remove it by hand once. That check is a best-effort guard:
a job run through a wrapper is not seen. A row that wakes a coordinator is
refused too (F957; russ, 2026-11-14: "if it's a timer (banned!) then it may
be wasting tokens doing 'nothing'"): `parse_table` splits the command as the
shell does and refuses a word that ends in `foreman_session.py`, `tell.py`,
`wake_orchestrator.py`, `wake-orchestrator.sh` or `.session.json`, quoted or
not, or runs `dashboard_lanes.py sweep-deferred` (it queues a
`foreman_session.py` unit per coordinator), because a coordinator wakes
on an event, never a timer. The repository defaults to
`$BUILD_WORKSPACE_DIRECTORY`, else the checkout the file is in; a lane is
not accepted as a default, so pass `--repo`. `--dry-run` prints the crontab
it would write; `--check` exits 1 when the installed one differs. To pause a
job, remove its row and run the installer again.

A job whose message names a quota source, a plan or a price (the dated
one-off wakeups) is not a table row: it stays in the local crontab. Those
lines and the sweeps' finish notices still call
`~/.config/dcfs/wake-orchestrator.sh`: `foreman.py`'s `default_wake_cmd`
falls back to it when no dispatcher is set, so the script stays until
cron sets `DCFS_DISPATCHER` for those jobs. The tests are
`//tools/agents:cron_install_test`, with a fake `crontab` program; the real
crontab is never touched.

## followups

`docs/plan/followups/` lists every promise and deferral (id, date, owner,
trigger, what, status; `docs/rules/orchestrator/followups-file.md`). Its
triggers fire on their own, because a trigger no one watches went unnoticed
(F1: the 25.71 fact-check merged and the orchestrator learned of it only when
russ asked; russ, 2026-10-24: "Agreed to do your recommendations for missing
triggers.").

```bash
python3 -I tools/agents/followups.py fired [--repo DIR]
```

`fired` prints, tab-separated and in number order, the id, owner, trigger
and text of each open row whose trigger has fired, and nothing when none
has. It exits 1, with the defects on stderr each naming its file, for a
missing directory or a malformed row file, and when `git log main` fails
while a `merged:` row is open.

The rows are one file each, `docs/plan/followups/F<n>.tsv` holding row
F<n>'s one line (F853; russ, 2026-11-11: "The followups.tsv is a major
problem. It keeps causing issues. Break it up into multiple files right
now."). A branch from before the split moves onto it with `migrate`: where
`git rebase origin/main` stops on `docs/plan/followups.tsv`, run

```bash
python3 -I tools/agents/followups.py migrate
```

in the lane. It writes the rows the stopped commit adds or changes as
files, resolves the single file as deleted and stages both; then
`git rebase --continue`. A row the commit drops is kept and named on
stderr, since land refuses a lost row. Where main changed a row the commit
changes too, or holds another row under an id the commit adds, writing
would lose main's: `migrate` writes the other rows, leaves the single file
unresolved and prints main's line, the commit's and what to do. The
resolution is stated, not guessed: stage the row merged by hand (or leave
main's) and rerun with `--resolved ID`, or take a number from
`f-number allocate` and rerun with `--renumber ID=NEW`, which also sends
that row's changes in the branch's later commits to NEW. A renumber is kept
in the merge backend's `rebase-merge/` (so not under `git rebase --apply`)
and stays one-to-one: a later commit's own row under NEW is refused until
it is renumbered too.

A trigger is one of these forms, each optionally followed by a note in
parentheses (`merged:25.27 (the benchmark note lands)`), or free text:

- `merged:STEP` fires when a commit on `main` has a subject whose first word
  (up to a colon or a space) is STEP: `25.71: fact-check the survey` and
  `25.71 review: x` fire `merged:25.71`; `25.71a: x` does not (a slice is its
  own step);
- `closed:ID` fires when row ID, which must be a row, has a status
  starting with `done`;
- `date:YYYY-MM-DD` fires on that day and after;
- anything else, such as `next foreman brief` or `25.71 fact-check merged`, is
  free text: it never fires, and the orchestrator reads it by hand.

A row is open when its status is empty or starts with `open`; a `done` or
`standing` row never fires. `//tools:repo_shape_test` checks the rows
(`followups_shape`): each file named `F<n>.tsv` by the id on its one line
of six fields, no other entry in the directory, no single
`docs/plan/followups.tsv` left, a real date, an owner, a trigger that is a
well-formed form or free text (a trigger that starts like a form and is not
one, `merged:` alone or `date:soon`, is reported, not taken for free text)
and a `closed:` naming a row.

**The wake.** The dashboard refresh (`dashboard.py refresh`, run by the
`dcfs-dashboard-refresh.timer` systemd user timer every 15 minutes, and by
foreman at the end of each run) calls `followups.wake_new` with the fired rows.
For those owned by `orchestrator` and not yet attempted, it records their ids
in `~/.cache/dcfs/followups-attempted.json` and then runs
`~/.config/dcfs/wake-orchestrator.sh "MESSAGE"` once, naming the rows and
quoting each row's `what` on one line, cut to 80 columns with its `...`
included (`followups.shorten`; the wake message keeps the 80-column cut of
the repository's line width, `docs/rules/style/markdown-style.md`, while the
dashboard's open follow-ups panel cuts to 100, russ, 2026-10-24).
A row is attempted once: a second refresh finds
it recorded and runs nothing, whether the first attempt succeeded or not.
Nothing fired, nothing new, a row of another owner, a section the refresh could
not read this time and an unset script (`wake_script` of `Env`) all run
nothing. A state file that cannot be read or written stops the wake with an
error, because the next refresh could not tell what was attempted. The message
goes to the orchestrator the switch file names (see `wake_orchestrator`), so
switching orchestrators changes only that file.

A wake that fails (the script exits non-zero, cannot be run, or outlives
`WAKE_TIMEOUT`) is one `followups:` error line in that refresh and is not
repeated. To wake for a row again, delete its id from the state file.

How this complies with the timer and retry rules (`docs/style.md` 1.11 and
1.12; `no-timers`, `timers-host-tools`, `no-retry-loops`): nothing here
sleeps, polls or loops over attempts, no timer is added, and a failed
operation is reported, not tried again. The only timer is the existing
15-minute refresh, which exists to read state nothing signals (the clock, a
commit landing, a file edited by another session). The one timeout is
`WAKE_TIMEOUT` (300 s) on the wait for the script, which the refresh makes
while holding the dashboard lock: a wedged script cannot say it is stuck,
which `no-timers` permits a timeout for, and without the bound it would block
every later refresh. The value is measured: three wakes took 10.6 to 11.5 s
on 2026-10-24, and 300 s is 26 times the slowest (the comment in
`dashboard.py`). The script runs in a session of its own
(`followups.run_in_own_group`), and on a timeout the whole process group is
killed, so the `claude -p` it started does not outlive the refresh.

The tests are `//tools/agents:followups_test` (over real git repositories
with a fake wake command) and, for the dashboard's section, panel and wake,
`//tools/agents:dashboard_test`.
