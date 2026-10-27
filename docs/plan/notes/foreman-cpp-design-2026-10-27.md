# The foreman in C++: design against the lifecycle model

Status: a proposal by foreman-5 for Main and russ, written before any code
(F187: new tools are C++; F187m: `formal/foreman.tla`, merged). It decides
nothing that russ has not ruled; section 7 records Main's rulings on its
four questions.

## 1. What this replaces, and why now

`tools/agents/foreman.py` is 4,072 lines: one 770-line `run_foreman`, the
backends (agy, claude, opencode), quota gates, review rounds, history checks
and the summary. `formal/README-foreman.md` says what it does not do: a turn
that ends while children live kills them (F194), a notice goes to whoever
`wake_orchestrator` defaults to, a dirty or private branch is reset by
`git checkout -B <branch> FETCH_HEAD` (`foreman.py:1107-1108`, the `checkout` and
`dirty` known bugs) and no ordered event record exists, so the model cannot be
checked against a real run (the model's "missing production events").

Tonight's evidence, each tied to the model action that forbids it:

| Observed | Model obligation |
|---|---|
| Haiku `--single` foremen end the turn with background tasks running; `foreman.py` exits and the runs die with it | `NoOrphans`, `StopsFinish`: a run ends only after every recorded child has exited |
| A foreman exits after every report | a report is a message that needs its own acknowledgment (`EveryMessageAcknowledged`); the session outlives it |
| `run5.sh`: an `until grep -q MARKER log; do sleep` loop outlived its run | `Wait` is a blocking consumer with no timer; `StopExact` reaps every recorded child of the run |
| notices reached Main instead of the foreman that launched the run | `RoutingCorrect`: Main hears ready/finished/escalation, only the Launcher hears completion |

## 2. Shape: one binary, three roles

One C++ binary, `//tools/agents:foreman`, with subcommands. Python keeps only
what it already has until each piece is ported (the freeze permits growth,
not new tools).

- `foreman launch`: the launcher the sub-orchestrator calls. It does the claim
  and preflight (section 4), writes `launch.json` (lane, branch, step, the
  **launcher's return address**, the child limits) and starts the run owner
  detached (`setsid`, own process group). It returns the run id at once.
- `foreman run`: the run owner. It is the only process that spawns children
  (worker, reviewers, history checks), records each before it spawns, and
  appends every lifecycle event to `journal.jsonl` (section 5). A turn ending
  is a journal event, never an exit: the owner exits only when `Complete`
  holds (all children reaped, the report acknowledged).
- `foreman wait RUN`: blocks on the run's journal (inotify/`pidfd` on the owner)
  until the run's state changes or it ends. This replaces every shell polling
  loop an agent writes (`until grep`, `tail --pid`): the wait belongs to the
  tool, dies with its caller, and cannot match its own command line.

Session persistence (F194) is not the binary's job: a foreman is an opencode
or claude session resumed by message. The binary guarantees that what the
session started survives the session.

## 3. State machine, taken from the model

The owner's states are the model's `status[r]` values; transitions are the
model's actions, one function each, so a reader can lay the TLA+ beside the
code:

`Admit`/`Refuse` (claim) → `Reserve` → `Spawn` → `ChildExit` → `Limit`/`Resume`
(quota) → `Complete` → `Release`; `StandDown`/`Honor`/`Signal`/`EndStop` on a
stop; `Escalate`/`Deliver`/`Ack` for every message.

Rules the code follows because the model checks them:

1. **No exit with live children.** Process exit is reached only through
   `Complete` or `EndStop`; both require every recorded child reaped. A worker
   turn that ends with a child still running (the Haiku case) moves the run to
   `waiting` and the owner blocks in `wait` on that child.
2. **Children are recorded before they exist** (`Reserve`, then `Spawn`): the
   pid, start time and process group go to the journal and `children.json`
   (stable handle, not a bare pid: the `reusedId` limitation). A worker's
   descendants share the run's process group, so a loop the worker starts is
   reaped by `Signal`; the owner kills the group, never `pkill -f`.
3. **Stop is exact.** Only recorded live children of this run are signaled
   (`StopExact`); a second signal to the same id is not sent.
4. **Quota is a state, not a failure.** `Limit` records the source (reading or
   error text) and the reset time; the run is `blocked` and `Resume`s itself
   at the reset with no wake from Main (`QuotaEventuallyResumes`). Cancelled
   runs stay cancelled.
5. **One message, one id, one ack.** Every notice and report has an id in the
   outbox; it is erased only on the receiver's acknowledgment, and a
   redelivery on the next start covers a dead launcher (`noRedrive`).

## 4. Claim and preflight (the checkout bug)

`Admit` is atomic: `flock` on `<lane>/.foreman.lock` (outside the work tree),
held for the run's life by the owner, so a second `launch` is `Refuse`d with
the holder's run id and nothing changed (`RefusalUnchanged`). Preflight
**reads before it writes**: dirty tree → refuse; the branch exists with
commits main lacks → continue it (or refuse, per a flag), never reset;
the fetch happens only after the decision. `git checkout -B ... FETCH_HEAD` is
not ported.

## 5. The journal and trace validation

`journal.jsonl` is an append-only, `fsync`ed, one-line-per-event file in the
run directory: `{seq, ts, run, action, role, peer}` in the shape of
`ForemanTrace.tla`'s `<<action, run, role-or-notice, recipient-or-reset>>`.
Events are the "needed recorder events" of `README-foreman.md`: claim/refuse/
release, preflight with pre/post refs and dirty state, child reserve/spawn/
signal/reap, stand-down record and receipt, outbox enqueue/receiver-wait/
ack, quota block/resume, merged/blocked/clerk outcomes. Every run
directory is then a trace; `foreman trace RUN` prints it for
`tools/gate_trace_validate`-style checking against `ForemanTrace.tla`, and a
Bazel test replays recorded fixtures from real runs through the validator
(the model's `trace_foreman*` tests today only check hand-written fixtures).

Order test first, as F182-F185 did for the gate: (a) journal writer and its
reader, with the trace validator accepting a real run's journal; (b) the
lifecycle with fake children; (c) real backends.

## 6. Port order (smallest first, each its own step)

1. `journal` library + `foreman trace`; validator accepts a run recorded by
   today's Python through a thin recorder added to `foreman.py` (Python may
   grow). This proves the model against reality before the rewrite.
2. Claim, preflight, `launch`, detached owner with the child table: the
   lifecycle with a fake worker (the orphan, stop, routing, quota tests).
3. `wait` and the outbox/ack routing (launcher address in `launch.json`).
4. Backends one at a time behind one `Backend` interface: opencode, claude,
   agy last (agy is the least used).
5. Review rounds, history checks, summary; then delete the Python.

## 7. Rulings (Main, 2026-10-27; none goes to russ)

1. **JSON: no new dependency.** `protobuf` 36.2 is already a `bazel_dep`
   (`MODULE.bazel:16`), so the journal and the CLIs' stream-json use its JSON
   utilities: the journal is protobuf messages written with
   `JsonPrintOptions`; the CLIs' stream-json is parsed into
   `google.protobuf.Struct` with `JsonStringToMessage`, then into typed
   messages. Authority: `docs/rules/design/reuse-existing-paths.md` (russ,
   2026-10-25) and `docs/rules/style/one-copy-of-each-library.md` (russ,
   2026-10-24: at most one copy of any library); Main's ruling named
   `docs/rules/style/cpp-third-party-libraries.md`, which does not exist in
   the tree, so those two are what this note cites. If protobuf's JSON cannot
   express something the foreman needs, that is reported before anything is
   added.
2. **Launcher address.** Main is not the fallback for a report. Per F187m
   (`213c0f07`: each report receives its own acknowledgment), a report for a
   dead foreman stays in that foreman's durable outbox and is delivered when
   the same-named foreman restarts and acknowledges it. Main gets one notice
   that the foreman died, so it can relaunch it, never the report. The model
   gains the liveness property: a report in the outbox of a foreman that is
   eventually relaunched is eventually acknowledged.
3. **Recorder in the Python first.** F187 allows new Python code in existing
   tools. Stage 1 adds the recorder to `foreman.py`, test first, with the
   trace checked against `ForemanTrace.tla`.
4. **Stage 2 after stage 1.** Claim, child table and a detached owner with a
   fake worker follow the recorder.

## 8. Stage 4a: the Backend interface and opencode (F187s4a, 2026-10-27)

What the code does where section 6 item 4 left it open:

- `Backend` (`tools/agents/foreman_backend.h`) has two pure methods:
  `Command(TurnRequest)`, the program, argv, environment, directory and stdin
  text of one turn, and `Read(events, exit_code)`, a `TurnResult`
  (`foreman.proto`) of the finished turn. The owner does the fork, the files
  and the journal. `LaunchSpec.backend` names it (`""` is the shell roles of
  the fake workers, `"opencode"`); `MakeBackend` is in `foreman_backends.h`.
- A turn's prompt is a file the child reads as stdin; its stdout and stderr are
  `<role>.out` and `<role>.err`; its result is `<role>.result.json`.
- The stream is read line by line into `google.protobuf.Struct` (the session,
  whatever the shape), then, for the event types the backend reads, into
  `OpencodeEvent`. The inline config is written as text in order, not printed
  from a `Struct`: opencode takes the last matching permission rule and a
  protobuf map has no order.
- `waitid` reports si_code and si_status (`syscalls::WaitIdResult`) so that the
  owner has the exit code to give `Read`.
- Not ported, and why: the checks of `opencode session export` in foreman.py
  (`opencode_model_name`, `opencode_directory_error`, `forbidden_answer`: who
  answered, and where the session ran). They need a second child of the same
  role, which `Reserve` (one child per role) does not allow, so they need a
  model decision first. They are not in the code until a step takes it; the
  argv, the inline config's directory and provider lists, and the model
  refusals are what keeps a run in its lane and off the paid providers
  meanwhile. Session continuation (`--session`) is left out the same way:
  nothing sets a session before the resume step.

