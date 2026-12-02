# The foreman inbox model

The model is `foreman_inbox.tla`. It is the design of a persistent
coordinator's message path, written before its code: the step after it
rebuilds `tools/agents/foreman_session.py` on it, and C++ slice 3 follows the
same model.

The problem (russ, 2026-11-01): `foreman_session.py` serializes every message
to a coordinator on a blocking `flock` of `<state>.lock`, and the sender runs
the coordinator's turn itself while it holds the lock. A sender therefore waits
behind the recipient's running turn. Messages land late and out of order and
time out at 30 minutes, and a withdrawal of a design reached a foreman after it
had acted on the design. The goal: a send returns at once; messages are durable
and read in order at the recipient's next turn; a busy recipient never blocks
the sender. Today's send is two known bugs: `blockingSend`, the wait on the
lock, and `inlineTurn`, the turn run by the sender.

Contents:

1. [What it models](#what-it-models)
2. [Decisions](#decisions)
3. [Properties](#properties)
4. [Configurations and known bugs](#configurations-and-known-bugs)
5. [What it does not cover](#what-it-does-not-cover)
6. [Trace validation](#trace-validation)
7. [Answers for the Python step](#answers-for-the-python-step)
8. [Open points](#open-points)
9. [What the Python step decided](#what-the-python-step-decided)
10. [The live reader](#the-live-reader)

## What it models

One recipient, with an inbox directory, a session lock and a sequence lock.
Senders (`Count`: "a" sends two messages, "b" one) send one message at a time:

1. `Begin`: write the message to an unnamed file in the inbox directory
   (`open(2)` with `O_TMPFILE`) and fsync it. A send that dies now leaves no
   file.
2. `SeqLock`: `flock(LOCK_EX)` on the sequence lock. Only senders take it, so
   this waits only while another send holds it for its claim, its store and
   its link.
3. `Claim`: read the persistent counter. One higher is the message's name.
4. `Store`: write the name back as the counter, to a temporary file that is
   fsynced and renamed over the counter file.
5. `Link`: `linkat(2)` the unnamed file to the name, fsync the directory and
   release the sequence lock. The name was never given before, so the link
   cannot meet `EEXIST`; if it does, the send reports the bug (`clash`) and
   does not try again.
6. `Try`: `flock(LOCK_EX|LOCK_NB)` on the session lock. If the lock is held,
   the send returns: the holder will see the file.
7. `Spawn`: if it got the lock, start a detached drainer, which inherits the
   lock, and return. A drainer that did not inherit it would run with the lock
   free once the send returned: the known bug `lockNotInherited`, where
   `TurnHoldsLock` fails.

The drainer, while it holds the lock:

1. `List`: list the inbox in name order. If it holds messages, write their
   names to the mark file, keeping the names the old mark held.
2. `Read`: start one turn of the coordinator's CLI with every listed message.
   The drainer's child first takes the turn lock, which waits while an older
   CLI still runs ([Decisions](#decisions), the turn lock). The CLI taking its
   prompt is the read. A message whose name the old mark held is told that it
   may repeat.
3. `Ack`, one message at a time: delete the messages. Read is ack (russ's
   ruling), so the ack follows the read at once, while the turn runs.
4. `Clear` the mark, and `Wait` for the turn to end (`TurnEnd`). Then list
   again.
5. On an empty listing: `Release` the lock, then `Recheck`: list once more.
   If a message is there, `Retry`: try the lock again and drain. If the try
   fails, the new holder drains it.

The CLI does not get the session lock. It holds the turn lock for as long as
it runs, and it is killed when its drainer dies. The kill comes after the
death: a turn whose drainer died runs on as an orphan until the kill lands
(`OrphanEnd`), and the next turn waits for it on the turn lock.

A sender or a drainer may die at any step (`CrashSender`, `CrashDrainer`,
`CrashReleased`; `MaxCrashes` in all), and the kernel releases the locks it
held. `RedriveStep` is the sweep: a call that tries the session lock while
messages wait, and drains if it gets it.

Drainers are processes; a slot (`Slots`) names the one that holds the lock.
Only a lock holder has one: a drainer that released the lock keeps nothing but
its step, so the released ones are counted (`rechecks`, `retries`), not named.
One slot is enough, and `SendNeverBlocks` would fail if a send that got the
lock found none free. (With named drainers, four slots ran out in the crash
configuration: drainers that had released the lock lingered at their
re-checks.)

## Decisions

**Names: a counter under a sequence lock that only senders take** (russ,
2026-11-01, on the deciding review's recommendation). Under a blocking
`flock` on a separate lock file, a send reads a persistent counter, writes it
back one higher and links its message to that number; then it releases the
lock and tries the session lock as before.

- A send waits only behind another send's claim: no drainer, turn or sweep
  takes the sequence lock, and the holder's `Claim`, `Store` and `Link` wait
  on no lock or process. So a send never waits on the session lock or on a
  drainer (`SendNeverBlocks`). The wait is not a few system calls, though:
  the holder fsyncs the counter's temporary file and the directory under the
  lock, so it lasts as long as the disk takes for those. The kernel releases
  the lock of a send that dies.
- The lock is what keeps names apart and in order. A send that skips it can
  read the counter while another send has read it and not yet stored it; both
  take the same name and the second link meets `EEXIST`: the known bug
  `noSeqLock`, where `NoClash` fails. A send that releases it after the store
  and before the link lets a later send link a higher name first, and a
  drainer read it first: the known bug `linkAfterUnlock`, where `NameOrder`
  fails.
- The first attempt cannot fail: a name is never given twice, so the link
  never meets `EEXIST`, and the design needs no retry loop
  ([no retry loops](/docs/rules/style/no-retry-loops.md): "a design in which
  the first attempt cannot fail that way"). An `EEXIST` is a bug the send
  reports (`NoClash`).
- Names need no clock, and they give one order across senders: the links
  happen in the order of the names, so the coordinator reads in name order
  (`NameOrder`), and a send that began after another returned has a higher
  name (`RealTimeOrder`). A hold sent before another sender's go is read
  first.
- The counter is written before the link. A send that dies between the two
  leaves a gap in the names, which nothing needs filled. A counter written
  after the link could go stale when a send dies between the two, and give the
  next send the same name. With `rename(2)`, which replaces the new path
  (`man 2 rename`), that send would replace the message: the known bug
  `renameOverwrites`, where `NoLoss` fails. Without the crash it holds
  (`MC_foreman_inbox_rename_nocrash.cfg`).

The two alternatives the model had before: a name one more than the highest
listed, claimed by `link(2)`, needs a re-pick after each `EEXIST`. That is a
retry loop, which needs russ's approval, in the code, the model and the trace.
A nanosecond timestamp and a pid needs a clock that never goes back:
`CLOCK_REALTIME` can be stepped back, and `CLOCK_MONOTONIC` restarts at boot,
so a message kept over a reboot would sort after newer ones.

**Read is ack, at the read, not at the turn's end.** A turn takes minutes, and
an ack at its end would read the whole batch again after a crash or a failed
turn. Read and ack cannot be one step: the read is the CLI taking its prompt,
and the ack is an unlink. So a crash between them reads the batch again, and
there is no exactly-once without the receiver's own record. The ack never
comes before the read, because a crash between them would lose the batch (the
known bug `ackFirst`). A message is therefore read at least once, and twice
only after a drainer died between its read and its ack. The mark file makes
that repeat visible: the turn that reads a message again is told that it may
repeat (`DuplicatesMarked`; the known bug `noMark`). So the receiver's text
must be idempotent. One false mark remains: a drainer that died after its mark
but before the read leaves names that were never read, and the next read of
those messages says "may repeat". The other false mark the review found, a
drainer that died after all its acks but before it cleared the mark while a
new send took one of the acked names, cannot happen: names are never given
twice, so an old mark names only the messages it was written for.

**The CLI does not get the lock, and it dies with its drainer.** A `flock`
belongs to the open file description: descriptors duplicated by `fork(2)` or
`dup(2)` share it, and it is released when all of them have been closed
(`man 2 flock`). A lock passed to the CLI reaches whatever its turn starts in
the background, which keeps it after the turn; then every send and re-check
finds it busy and nobody drains: the known bug `lockPassed`. So the model
assumes that a held lock means a drain is under way: only a send between its
try and its spawn, and a drainer, hold it (`TurnHoldsLock`: a turn runs only
while its drainer holds the lock). The orphan turns that held the session lock
in the earlier design are gone. A turn can still outlive its drainer, so the
turn lock below keeps it from running beside the next one.

**The turn lock, and the kill as a step of its own.** The inbox runs on
the host, so the kernel that matters is the host's (6.8.0-146-generic, the
Ubuntu 6.8 line). Ubuntu's source is not kept here; the symbols below are
those of upstream v6.8 (`~/Sources/linux`, tag v6.8). In `do_exit`
(`kernel/exit.c`, line 811) `exit_files` is at 866, `exit_task_work` at 871 and
`exit_notify` at 891. `exit_files` (`fs/file.c`, 456) reaches `close_files`
(412) and `filp_close` (`fs/open.c`, 1523; `locks_remove_posix` at 1518 drops
the record locks of the closing owner); `fput` queues `____fput` as task work
(`fs/file_table.c`), whose `__fput` calls `locks_remove_file` (line 368) and
so drops the flock. That task work runs in `exit_task_work`, before
`exit_notify` (via `forget_original_parent`, line 690, which sends
`pdeath_signal`, lines 710-711). A flock belongs to the open file description,
so a child that inherited the descriptor keeps the lock until it closes it
too. The model plays the worse order and so holds under either: a kill that
lands before the lock is freed is `OrphanEnd` straight after `CrashDrainer`.
The real kernel frees the lock first (this ordering, on the host kernel): a
dying drainer's session lock is freed before its children are signalled, so
until the `SIGKILL` lands, the old CLI runs while a sweep or a send may take
the session lock and start a new drainer. The model plays the kill as its own
step, `OrphanEnd`, after `CrashDrainer`. Without a guard, a second turn starts
on the same session: the known bug `noTurnLock`, where `OneTurnAtATime` fails.
Its counterexample (`CrashDrainer`, `RedriveStep`, `List`, `Read`, with the
orphan still running) is the window, and it is the counterexample the earlier
`noKill` cell had.

The guard is a per-recipient turn file and a POSIX record lock on it:

- The drainer's child, after `fork(2)` and before it `execve(2)`s the CLI,
  takes a write lock on the turn file with `fcntl(F_SETLKW)`, which waits
  while a conflicting lock is held (`man 2 fcntl`, "Advisory record
  locking"). The CLI keeps the lock: record locks "are not inherited by a
  child created via fork(2), but are preserved across an execve(2)". So the
  CLI's own children never hold it.
- The lock is "automatically released when the process terminates", so the
  next drainer's child gets it only when the old CLI, an orphan or not, has
  exited.
- The child takes the lock itself rather than the drainer. A lock the drainer
  took would be the drainer's, which its child does not inherit and which
  would conflict with the child's own. Releasing it before the `fork` would
  open a gap between the release and the child's lock.
- The child does not set `FD_CLOEXEC` on the turn file's descriptor, so the
  CLI inherits it: a process that closes any descriptor of the file loses all
  its locks on it (`man 2 fcntl`, the first of the "unfortunate
  consequences"), and the exec's close of a close-on-exec descriptor counts.
- Only drainers take the turn lock, never sends, so `SendNeverBlocks` holds:
  the wait is the drainer's, and the session lock it holds meanwhile makes a
  send return at once.

The kill is still needed, because it bounds the wait. The drainer's child sets
`PR_SET_PDEATHSIG` to `SIGKILL` and then checks `getppid()` against the
drainer's pid, saved before the `fork`; if they differ, the drainer died before
the `prctl` and no signal will come, so the child exits instead of starting the
CLI. That is the `prctl` race: "If the parent thread and all ancestor
subreapers have already terminated by the time of the PR_SET_PDEATHSIG
operation, then no parent-death signal is sent to the caller" (`man 2 prctl`,
`PR_SET_PDEATHSIG`). The same page says the setting "is preserved across
execve(2)" except for a set-user-ID, set-group-ID or capability binary, which
the CLI must not be. The check comes before the `F_SETLKW`, so a child
whose drainer died while it waited for the lock is killed in the wait. A CLI
that is never killed keeps the next turn waiting for as long as it runs. The
model does not assume that a CLI ends a turn whose drainer is gone, so that
wait can be for ever: the known bug `noKill`, where `EveryMessageRead` fails
and every invariant holds.

The model's grain: `Read` takes the turn lock, starts the CLI and reads in one
step, so a drainer that dies before `Read` leaves no turn. In the system its
child may already hold the turn lock, and its CLI may even take the prompt
before the kill lands. That CLI holds the turn lock, so the next turn waits for
it as for any orphan. Its batch was not acked and its names are in the mark, so
the next turn reads it again, marked, just as after the model's crash at
`Read`. Leaving it out changes no property; `got` only misses a read whose
repeat is marked anyway.

**The second listing after the release.** Between the drainer's last listing
and its release, a send can link a message and find the lock still held. That
send returns, and without a second listing nobody comes for the message (the
lost wake): the known bug `noRecheck`, where `NothingStranded` fails.

**The sweep: a try of the session lock on every `foreman_session.py` call, and
at a foreman job's start and end, with no timer**
([no timers](/docs/rules/style/no-timers.md)). A send that dies between its
link and its lock attempt, or a drainer that dies, leaves a message that only
a later lock holder reads: the next send or the sweep. Without one the message
can wait for ever: the limitation `noRedrive`, where `EveryMessageRead` fails.
`RedriveStep` stands for those calls, and its weak fairness assumes that one
comes while messages wait. So after a crash a message is read only once some
later call tries the lock; with no crash, the send's own try and the drainer's
second listing are enough.

## Properties

| Property | Says | Checked by |
|---|---|---|
| `NoLoss` | a linked message is in the inbox, read, or a live drainer's | all |
| `NoDuplicate` | no message is read twice | `MC_foreman_inbox.cfg`, `MC_foreman_inbox_stream.cfg`, and the two `_nocrash` controls |
| `DuplicatesMarked` | a message read again is told it may repeat | all |
| `PerSenderFifo` | a sender's messages are read in its order | all |
| `RealTimeOrder` | a message whose send returned before another's began is read first | all |
| `NameOrder` | messages are first read in name order, the order of their links | all |
| `NoClash` | no link meets `EEXIST` | all |
| `OneSeqHolder` | one send at a time holds the sequence lock | all |
| `OneTurnAtATime` | at most one turn runs, an orphan's included (so `got` is one total order) | all |
| `TurnHoldsLock` | a turn runs only while its drainer holds the lock | all |
| `SendNeverBlocks` | a send's step can be taken now, or it waits for the sequence lock another send holds | all |
| `NothingStranded` | with no crash, no message waits once no send and no drainer runs | all |
| `OneMessagePerName`, `TypeOK` | the shapes | all |
| `DeferredIsWoken` | a batch admission refused (`Defer`: the messages stay queued, the drainer ends) is drained again once a Claude reading has come (`Reading`, then `WakeDeferred`); `NothingStranded` lets a deferred inbox stand | `MC_foreman_inbox.cfg`, `MC_foreman_inbox_crash_live.cfg`, `MC_foreman_inbox_view.cfg` |
| `IdleEnds` | a live CLI with stdin open, nothing to read and nothing held does not stay so for ever: the drainer ends it | `MC_foreman_inbox_stream.cfg` |
| `TurnNotCut` | stdin is not ended while a turn the CLI starts from a task's notification is due | `MC_foreman_inbox_stream.cfg` |
| `EveryMessageRead` | every linked message is read, if every process runs and, after a crash, a later call tries the lock; with `Timers` also while a turn never ends (a wakeup the CLI keeps) | `MC_foreman_inbox.cfg`, `MC_foreman_inbox_crash_live.cfg`, `MC_foreman_inbox_stream.cfg`, `MC_foreman_inbox_view.cfg`, `MC_foreman_inbox_stream_view.cfg` |

In the table, "all" means the three configurations `MC_foreman_inbox.cfg`,
`MC_foreman_inbox_crash.cfg` and `MC_foreman_inbox_stream.cfg`. The others
check less: the `_nocrash` controls
(`MC_foreman_inbox_ackfirst_nocrash.cfg`,
`MC_foreman_inbox_rename_nocrash.cfg`) the same invariants as
`MC_foreman_inbox.cfg`, `NoDuplicate` included; the four replay traces
(`MC_foreman_inbox_trace.cfg`, `_trace_crash`, `_trace_overlap` and
`_trace_busy_retry`) that list without `NoDuplicate`;
`MC_foreman_inbox_trace_ack_after_turn.cfg` no invariant, and it must be
rejected (a TLC deadlock at the drainer's wait); the
`MC_foreman_inbox_reach_*.cfg` only `TypeOK` and their witness. The
configurations that name `VIEW LiveView` check properties only, no
invariant.

`got`, the sequence of what the coordinator read, is the total order per
recipient; `OneTurnAtATime` keeps it one sequence.

## Configurations and known bugs

From TLC, 2026-11-01:

- `MC_foreman_inbox.cfg`: no crash. 7,478 distinct states (18,581 generated,
  depth 44), 12 s on one worker.
- `MC_foreman_inbox_crash.cfg` (invariants) and
  `MC_foreman_inbox_crash_live.cfg` (properties): one crash at any step,
  with the sweep. 176,910 distinct states (580,281 generated, depth 64),
  2 minutes on one worker, on 2026-11-01; 883,438 distinct states
  (3,028,902 generated) by 2026-11-20 (F1146 attributes the growth).
- The liveness checks name `VIEW LiveView` (`MCforemanInbox.tla`, F1146):
  `MC_foreman_inbox_crash_live.cfg`, `MC_foreman_inbox_view.cfg`,
  `MC_foreman_inbox_stream_view.cfg` (controls: the models without a bug,
  which must pass) and the property-only twins
  `foreman_inbox_<bug>_view.cfg` of the liveness known bugs and the
  `noRedrive` limitation. TLC makes one node of its graph for each value of
  the view. Specifying Systems, section 14.3.3 (p. 244), warns that a
  non-default view may stop before it has found every state and may make TLC
  report a temporal property wrongly; it does not say when a view is safe.
  What makes this one safe is a congruence, argued here (`MCforemanInbox.tla`
  and `MC.tla` point to this file): states with the same view have the same
  enabled steps and steps to states with the same view, and the two
  properties name only kept variables. It leaves out `prior`, `returned`,
  `named` and the order, the tag bit of each `got` entry and its repeats,
  which no guard reads; every step that changes one of them also changes a
  kept variable (`spc` or `dpc`), so no fair step becomes a stutter. The
  rule for a new variable: it stays out of the view only if no guard reads
  it, no property names it, every step that changes it changes a kept
  variable, and no update of a kept variable reads it; a variable that only
  an invariant reads may stay out only where that invariant is not checked
  under the view. The safety half, `MC_foreman_inbox_crash.cfg`, and the
  original known-bug configurations have no view and check every invariant
  on every state, because TLC checks an invariant on the first state of each
  view class.
  Measured through Bazel, uncached, on 2026-11-20 (one file for each target
  in `docs/plan/notes/f1146-view/captures/`): the crash liveness half takes
  188,318 distinct states with the view against 883,438 without it, 96 s at
  4 workers, at a one-minute load of 6.7 before the run and 6.8 after,
  against 736 s without the view, from a separate run about nine hours
  earlier
  (`docs/plan/notes/f1123-crash-split/captures/measure4.txt`). Each twin ends
  in a violation of the same property as its original
  (`Temporal properties were violated`), with a counterexample of the same
  shape: a behavior that stutters for ever (`closeIdle`, `noKill`,
  `noReadingWake`, `noRedrive`) or loops between `Schedule` and `Wake`
  (`noStream`). The last action before the stutter is in each capture. The
  `noRedrive` twin has no control with `Redrive = FALSE` and a crash that
  passes, since that is the limitation; `MC_foreman_inbox_view.cfg` differs
  from it by the crash and `MC_foreman_inbox_crash_live.cfg` by `Redrive`.
  TLC stops at the first violation its liveness check finds, so three twins
  ended with states still queued: `noReadingWake_view` (32 left),
  `noKill_view` (8,368 left, 2 workers) and `noRedrive_view` (725 left), as
  the "states left on queue" line of each capture shows. `closeIdle_view`
  (16,201) and `noStream_view` (9,635) searched the whole space, and their
  counts are those of the full graph.

- `MC_foreman_inbox_stream.cfg`: `Timers`, a turn that may hold a wakeup for
  ever (`Schedule`; `Wake` is not fair), no crash. The drainer lists the
  inbox again while the turn runs and writes the batch to the CLI's stdin
  (`Relist`, `Stream`); the CLI echoes it (`Echo`) or exits before
  (`EchoLost`: the batch stays in the mark and is read again as one that may
  repeat); the drainer ends stdin (`CloseStdin`) only with nothing waiting
  and nothing held (no wakeup, no listed task, no turn due from a task's
  notification), and the CLI exits when stdin has ended and nothing is held
  (`TurnEnd`). A held thing ends in `Wake` (no turn follows), or in
  `WakeTurn` and the `TurnResult` of the turn the CLI starts itself. `timer`
  is `none`, `held`, `due` or, for the old code, `spent`. F534: every message
  is read although the turn never ends. F1078: an idle CLI that holds nothing
  ends (`IdleEnds`), and the turn a task's end starts is not cut off its
  input (`TurnNotCut`).

Each known bug has the configuration of the same constants as its control.
With `MC_foreman_inbox.cfg`:

- `noStream` (control `MC_foreman_inbox_stream.cfg`): the drainer reads only
  when the turn has ended, as before F534. With a turn that never ends,
  `EveryMessageRead` fails.
- `closeIdle` (control `MC_foreman_inbox_stream.cfg`): the drainer ends stdin
  at an idle result although the turn left a wakeup (review finding F1 of
  F534). The CLI lives on with stdin closed, and a message that lands after
  is never read: `EveryMessageRead` fails. The same cut applies to a task
  that ends: the drainer ended stdin over a background task the stream
  listed, and a message that landed after the task's notification was never
  read.
- `taskEndKeeps` (control `MC_foreman_inbox_stream.cfg`): the drainer ends
  stdin at a result only. A task ends and no turn follows (the list goes
  empty with no end announced: `Wake`), so no result comes, nothing ends the
  idle CLI, and it holds the session lock for ever: `IdleEnds` fails.
- `closeBeforeTurn` (control `MC_foreman_inbox_stream.cfg`): the drainer ends
  stdin at the empty list that follows a task's end. A turn follows
  (2,317 of the 2,412 ends recorded in
  `docs/plan/notes/f1078-stream/captures/idle_order.txt`: the CLI's own from
  the notification in 2,244, one a batch the drainer streamed started in
  73), and that turn is cut off its input: `TurnNotCut` fails (`WakeTurn`,
  `TurnResult`).

- `noReadingWake` (control `MC_foreman_inbox.cfg`): admission refused a batch
  and a new Claude reading (`dashboard_lanes.py quota`, then the timer's
  `sweep-deferred`) sweeps nothing, so a quiet inbox is never drained:
  `DeferredIsWoken` fails.
  Admission-refused batches are modelled at most `MaxDefers` times (1).
- `blockingSend`: the send waits on `flock(LOCK_EX)` of the session lock, as
  today. `SendNeverBlocks` fails.
- `inlineTurn`: the send that gets the lock runs the drain itself and returns
  after it, as today's sender runs the turn. `SendNeverBlocks` fails.
- `noStart`: a send that gets the lock of an idle recipient returns without
  starting a drainer. `NothingStranded` fails.
- `noRecheck`: the drainer exits at its release. `NothingStranded` fails.
- `lockPassed`: the CLI gets the lock, and a process its turn starts keeps it.
  `NothingStranded` fails.
- `lockNotInherited`: the detached drainer does not inherit the lock from the
  send. `TurnHoldsLock` fails. The name is reused: in the branch's first
  design it was the CLI that did not inherit the session lock, a cell later
  renamed `noKill`. The test-first check runs every test target of the branch
  from its first commit to its last, so a target that existed at the first
  must still exist at the last; the name came back for the drainer's lock.
  `noKill` kept its name and its bug, the CLI that is never killed, but not
  its failure: before the turn lock it failed `OneTurnAtATime`, and now it
  fails `EveryMessageRead`.
- `noSeqLock`: a send does not take the sequence lock. Two sends read the
  same counter, and the second link meets `EEXIST`: the send reaches its
  `clash` branch, and `NoClash` fails.
- `linkAfterUnlock`: a send releases the sequence lock before its link. A
  later name is linked and read first: `NameOrder` fails.

With `MC_foreman_inbox_crash.cfg` (one crash):

- `ackFirst`: the batch is deleted before the turn reads it, and the drainer
  dies between the two. `NoLoss` fails, with `crashes = 1`:
  `MC_foreman_inbox_ackfirst_nocrash.cfg` runs `ackFirst` with no crash and
  every invariant holds, since the deleted batch is the drainer's until it
  dies.
- `noTurnLock`: the next drainer's child does not wait for the turn lock, and
  its turn starts while the dead drainer's CLI waits for its kill.
  `OneTurnAtATime` fails.
- `wakeNoLock` (F539): `wake_orchestrator.py` resumed the session with a
  turn of its own and took neither the session lock nor the turn lock, so it
  started beside a drainer's turn, or a drainer's beside it: two live agents
  on one session file (Knuth, 2026-11-05). `OneTurnAtATime` fails. The model
  has one lockless wake (`WakeStart`, `WakeEnd`, `wakeHold`), enabled under
  this bug only. The wake of the code is now a send: it runs
  `foreman_session.py STATE MESSAGE` and takes no turn of its own, so it is
  one of `Senders`, and `Bug = "none"` has no wake step. Two paths are
  outside the fix and still lockless, `wakeNoLock` live there: a
  `claude --resume ID` or an `agy --conversation ID` run by hand on a
  foreman session, and a `claude` or `agy` route of the wake with no state
  file beside the log. One wake is modelled because an endless stream of
  wakes starves a drainer's retry, a livelock of the environment, not of the
  protocol. A notice the wake queued can be read twice when the wake dies
  between the queue and the deletion of its `pending` file: the repeat
  carries no `MAY_REPEAT` mark (can repeat, must not lose).
- `noKill` (control `MC_foreman_inbox_crash_live.cfg`, which runs under
  `VIEW LiveView`): the CLI is not killed when its drainer dies, and the next
  turn waits for it on the turn lock for ever. `EveryMessageRead` fails;
  every invariant holds, as `MC_foreman_inbox_crash.cfg` checks.
- `noMark`: no mark file. `DuplicatesMarked` fails.
- `renameOverwrites`: the stale counter. The counter is written after the
  message is put in place by `rename(2)`; a send dies between the two, and the
  next send replaces its message. `NoLoss` fails;
  `MC_foreman_inbox_rename_nocrash.cfg` holds.

`limitations/foreman_inbox_noRedrive.cfg` is one crash with no sweep:
`EveryMessageRead` fails. The witness `MC_foreman_inbox_reach_redelivered.cfg`
says a message is never read again as one that may repeat, and TLC finds that
it is. The synthetic traces (below) walk a send that returns busy, a re-check
that drains a message, a retry that finds the lock held by the drainer a send
started, two sends whose claims take turns, and a sweep after a crash, so the
controls do not pass for want of those paths.

## What it does not cover

- **Power loss.** The model's crashes are process deaths. A host power loss
  needs the fsyncs: the message file's before the link, the counter's before
  the link, the directory's after the link (a send returns only after it),
  after the mark and after the unlinks. An ack lost to a power loss reads its
  message again, marked only if the mark survived too.
- **A CLI that fails before it reads.** `Read` always succeeds. A CLI that
  cannot start the turn must leave the messages for the next listing (no ack),
  and a CLI that never starts one keeps them for ever. Neither is modelled.
- **A hung CLI turn.** `TurnEnd` is weakly fair: the model assumes every turn
  ends. Since F534 a message that links during a turn streams into it, so a
  turn that never ends no longer strands the messages, but it keeps its
  drainer, and so the lock, for ever (see the next item for the one case
  the code makes on purpose). An orphan that `SIGKILL` cannot end
  (uninterruptible sleep) blocks the inbox the same way, with the new
  drainer holding the session lock. The design has no timer to notice; who
  sees a hung turn is the Python step's question.
- **A CLI that is never ended.** `CloseStdin` is fair and guards the real
  `timer`. Two things keep a CLI alive with its stdin ended. A wakeup
  (`ScheduleWakeup`, `CronCreate`): the code does not see it fire, so once a
  turn has called one stdin stays open, because no turn shows that the wakeup
  fired and left none (a recurring timer, a second timer). The model's `Wake`
  clears the timer, so the model ends such a CLI and the code does not: a
  drainer with a held wakeup lives as long as its CLI. A background task (a
  command run in the background, a Monitor): the code sees it begin and end,
  since the stream lists the running tasks (`background_tasks_changed`) and
  announces each end, so it is a timer whose end the code knows (`Schedule`
  is the announcement, `Wake` or `WakeTurn` the end). Nothing is lost
  (streaming goes on); ending a CLI held by a wakeup is a kill by the pid
  that F_GETLK on STATE.turn names. An end condition for a coordinator's
  wakeups is open.

  A stated limit, Main's ruling, 2026-11-22, row F1078, not russ's words: a
  task whose end the stream announces and that no turn follows, on a CLI that
  stays up. It is not modelled (`Wake` is the list going empty with no end
  announced), and the code keeps stdin open, since an announced end waits for
  a turn (`LiveFeed.tasks_changed`). Of the 2,412 ends recorded, 95 had no
  turn after them: in 94 the CLI exited and in one the drainer began a new
  turn. The old drainer had already ended stdin in all of them, so they do
  not show what a CLI with stdin open does. One run did (CLI 2.1.325, a
  14-minute background task, stdin open throughout): no ceiling message, no
  exit, and a turn of the CLI's own followed the task's end
  (`docs/plan/notes/f1078-stream/README.md`). No end with no turn after it
  on an open stdin has been seen.
- **What the turn does.** Its success, its output and its failure after the
  read are outside the model. Under read is ack, a failed turn's messages are
  not read again.
- **`readdir(3)`.** A listing is atomic here. One `getdents64` call takes the
  directory lock shared (`fs/readdir.c`) and `linkat` takes it exclusive
  (`fs/namei.c`), so a listing done in one call is atomic. A listing that
  spans several calls (a backlog after a hung turn) can return a later name
  linked during it and miss an earlier one, which would break `NameOrder` and
  `RealTimeOrder` in the system: the Python step must list in one call or
  re-list until stable. A drainer that misses a name lists again before it
  releases the lock. A send no longer lists.
- **A CLI that releases the turn lock early.** The model's turn holds the
  turn lock until it ends. A CLI that closes any descriptor of the turn file,
  or execs with it close-on-exec, frees the lock while its turn still runs
  (`man 2 fcntl`), and the next turn could start beside it. One test of the
  Python step must show that each CLI keeps the lock through its turn.
- **More than one recipient.** Each recipient has its own inbox and locks, so
  recipients do not interact.
- **The bootstrap.** A new coordinator's first turn learns its session id
  (`foreman_session.py`, the `READY` turn). In the inbox that turn is the first
  drainer's.
- **Migration** of today's `<state>.pending.jsonl` (answer 9 below).

## Trace validation

`ForemanInboxTrace.tla` replays events `<<action, process, argument>>`, one per
step, with no hidden step between them. The process is a sender (a string) or
a drainer's slot (a number). A retry or a sweep is named by the slot it takes,
0 if it takes none; a released drainer is 0 (they are not named). No code
emits the events yet. `MCforemanInboxTrace.tla` holds synthetic traces written
by hand: `Drain`, `Overlap`, `BusyRetry` and `CrashRedelivery` replay, and
`AckAfterTurn`, today's delete after the turn's end, is rejected. The Python
step emits the events, and its traces replace these. A send's wait for the
sequence lock is no step and has no event. Nor is a sweep that finds the
session lock busy: `RedriveStep` is enabled only while the lock is free, and a
busy try changes nothing, so the sweep emits nothing then.

| Event | Step | Argument |
|---|---|---|
| `begin` | `Begin` | |
| `seq_lock` | `SeqLock` | |
| `count` | `Claim` | the name |
| `store` | `Store` | the counter's new value |
| `link`, `exists` | `Link`, success or `EEXIST` | the name |
| `trylock` | `Try` | `got` or `busy` |
| `spawn` | `Spawn` | the drainer's slot |
| `crash_sender` | `CrashSender` | |
| `list` | `List` (and the mark) | the number listed |
| `read` | `Read` | the number read |
| `ack` | `Ack` | the name deleted |
| `clear`, `wait`, `turn_end`, `release` | `Clear`, `Wait`, `TurnEnd`, `Release` | |
| `recheck` | `Recheck` | the number listed |
| `retry` | `Retry`, named by the slot it takes | `got` (it took the lock) or `busy` |
| `crash_drainer`, `crash_released` | `CrashDrainer`, `CrashReleased` | |
| `orphan_end` | `OrphanEnd`: a dead drainer's CLI exits, killed or not | |
| `redrive` | `RedriveStep`, named by the slot it takes | |

## Answers for the Python step

The deciding review answered the nine open questions the model had, and russ
decided them on 2026-11-01. Answer 2 still lacks the event for opencode,
whose documentation names none ([Open points](#open-points)):

1. **Names and order**: the counter under the sequence lock
   ([Decisions](#decisions)).
2. **The read**: for each CLI, the earliest event it emits after it has taken
   the prompt; the ack follows it, and a CLI that exits before it leaves its
   messages unacked. One test per backend pins it.
   - claude: `--replay-user-messages`, "Re-emit user messages from stdin back
     on stdout for acknowledgment (only works with --input-format=stream-json
     and --output-format=stream-json)" (`claude --help`); the read is the
     replayed user message.
   - agy: the first `step_update` whose `step_type` is `user_input`
     (`docs/plan/notes/agy-long-sessions.md`, section 2, which lists the
     output events; `agy --help` names only the formats).
   - opencode: not answered; its documentation names no event (see
     [Open points](#open-points)).
3. **The sweep**: a try of the session lock on every `foreman_session.py`
   call, and at a foreman job's start and end; no timer
   ([Decisions](#decisions)).
4. **The lock descriptor**: not passed to the CLI. `os.open` makes a
   descriptor that is not inheritable (`os.get_inheritable` returns False);
   the sender passes it to the detached drainer alone (`subprocess.Popen`
   `pass_fds`, `start_new_session`) and closes its own copy, and the drainer
   starts the CLI without it. In the child, before `exec`, it sets
   `PR_SET_PDEATHSIG` to `SIGKILL`, checks `getppid()` against the
   drainer's pid saved before the `fork` (and exits if they differ), then
   takes the turn lock with `fcntl(F_SETLKW)` on a descriptor without
   `FD_CLOEXEC` (the Python step must read the `subprocess` docs:
   `close_fds` closes descriptors after `preexec_fn`, so a lock taken there on
   a descriptor outside `pass_fds`, or with a second descriptor of the turn
   file open, may be released before the exec) ([Decisions](#decisions), the
   turn lock). The signal follows the thread
   that created the child (`man 2 prctl`), so the drainer starts the CLI from
   the thread that lives as long as it does. Where these steps between the
   `fork` and the `exec` are written, in Python or in C++, is the next step's
   to decide.
5. **Temporary files**: `open(O_TMPFILE)` on the inbox directory, then
   `linkat(2)` through `/proc/self/fd/N` with `AT_SYMLINK_FOLLOW`
   (`man 2 open`, `O_TMPFILE`). A send that dies before its link leaves no
   file, so nothing needs cleaning. The filesystem must support `O_TMPFILE`;
   `man 2 open` lists ext2, ext3, ext4, UDF, Minix, tmpfs, XFS, Btrfs and
   F2FS among others.
6. **The mark and the text**: the mark holds one name per line, written to a
   temporary file and renamed into place. The prompt gives each message its
   id (its name), and says of a marked one: "message N may repeat one you
   already read; if you acted on it, do not act again."
7. **Names**: fixed-width zero-padded decimal, so that sorting by name is
   numeric order: 20 digits, the length of 2^64 - 1. The drainer parses each
   name and rejects one that does not match.
8. **The caller**: a send's exit status means only "durably queued". A failed
   turn is reported through a per-recipient outcome log or a notice. The
   Python step audits `wake_orchestrator.py` and the foreman's notices for
   callers that relied on today's status, the turn's.
9. **Migration**: the first drainer, holding the session lock, imports
   `<state>.pending.jsonl` in its order, before the messages of the inbox, and
   idempotently: it fsyncs the imported messages, then deletes the file.

## Open points

- **opencode's read.** Answer 2 has no event for opencode. Its documentation
  lists no events for `opencode run --format json`: the flag's row on
  https://opencode.ai/docs/cli/ ("run", Flags) says only "Format: default
  (formatted) or json (raw JSON events)". The server and SDK pages
  (https://opencode.ai/docs/server/, https://opencode.ai/docs/sdk/, "Events")
  name only `server.connected`, the first event of the HTTP `/event` stream,
  and not the events of `run` (all read on 2026-11-01). `opencode run --help`
  also names no event. The first event in
  `tools/agents/testdata/opencode_run_ok.jsonl` is `step_start`, which carries
  the session and message ids. That comes from one recorded run, not from the
  documentation. The Python step has to choose the event, from opencode's
  source or from tests against the CLI. Until it does, the proposed stand-in
  (not yet decided) is the end of the turn: a message counts as read only
  when the turn ends, so a CLI that dies mid-turn gets the message again,
  marked.

- **The kill's window** is closed by the turn lock ([Decisions](#decisions)):
  the `noTurnLock` counterexample is that window. What remains is the early
  release of the turn lock by a CLI that closes the turn file (above, under
  what the model does not cover), for a test to rule out.
- **A launcher CLI.** The turn lock and the kill cover only the process the
  child execs. If a backend's CLI is a launcher that forks the real agent, the
  launcher holds the lock and gets the `SIGKILL`, and the agent outlives it and
  runs beside the next turn, so `OneTurnAtATime` would fail in the system. The
  Python step's test, per backend, must check that the process running the turn
  holds the lock, or the next turn must wait for the whole process group.
- **What the CLI starts.** `PR_SET_PDEATHSIG` reaches the CLI, not its own
  children. They no longer hold the lock, so they cannot strand a message,
  but they can outlive the turn; killing the CLI's process group as well is
  the Python step's to decide.
- **The order of a migrated message.** Answer 9 reads the old messages first.
  How their names sort below the counter's, if they are linked into the inbox
  rather than read from the file, is the Python step's to settle; the model
  does not include the migration.
- **A hung turn** (above) has no detection in the design.

## What the Python step decided

`tools/agents/foreman_session.py` implements the model; its tests are
`//tools/agents:foreman_session_test`, with real processes and a fake CLI. On
the open points and the model's grain:

- **opencode's read** stays the stand-in: a turn that ends without an error
  is the read, and only then are its messages deleted. `opencode run --help`
  of opencode 2.1.2 (read 2026-11-01) names no event, as its documentation
  names none. A CLI that dies mid-turn gets its messages again, marked.
- **The listing.** `os.listdir` may take several `getdents64` calls. The
  drainer reads the counter before it lists and takes only the names up to
  it: each was linked before the counter was read (links happen in name
  order under the sequence lock) or is the one being linked, and only the
  drainer deletes, so a name present through the listing is in it. A name
  above the counter waits for the next listing. So a batch is a prefix of
  the names in their order, with no re-list loop.
- **Migration.** The drainer reads `<state>.pending.jsonl` as the head of
  its batch, before the inbox, under the key `pending` in the mark, and
  deletes the file at the ack, as it deletes the messages. A crash before
  the ack reads the notices again, marked. Nothing is copied, so they need
  no names below the counter's. A call of the version before the inbox,
  running during the upgrade, wrote the file only under a blocking `flock`
  of `<state>.lock`, the session lock, which the drainer holds from its
  read of the file to its delete: no notice is added in between and lost.
  A file the drainer cannot read is reported once per drainer and left; it
  is no waiting message, so a sweep starts no drainer for it.
- **A CLI that fails before it reads** leaves its messages. The drainer does
  not run them again by itself: a listing of only such messages ends its
  drain, and the next message (or a sweep) is the next try's event; a
  failed turn is reported in `<state>.drain.log`.
- **The steps between `fork` and `exec`** are in Python, a `preexec_fn`: the
  drainer is single-threaded, which is what the `subprocess` docs ask of it.
  The tests check that the process the child execs holds the turn lock
  (`F_GETLK` names its pid) and dies with its drainer.
- **Not done here:** whether a real CLI is a launcher (`claude`, `agy` and
  `opencode` are ELF executables, per `file(1)`; whether one forks the agent
  is not known), the kill of the CLI's process group, the detection of a hung
  turn, and the trace events of [Trace validation](#trace-validation).

## The live reader

F1299 (Main's instruction, answering russ's question of 2026-12-01,
"Shouldn't messaging be using the inbox anyway?") gives an interactive
coordinator, one russ talks to in a live Claude Code session, the same
inbox. `foreman_inbox_live.tla` models it beside the
drainer of `foreman_inbox.tla`; `tools/agents/README.md`, "The live reader
(`tell.py --hook`)", describes the code.

**What it models.** The mode, headless or interactive, changed by russ's
procedure. In interactive mode no drainer starts (`foreman_session.kick`);
the session's hooks read instead. At UserPromptSubmit and Stop a reader takes
the session lock without waiting, confirms the batch it gave the same CLI
process before, and gives the rest: there is no echo of what a hook gave, so
the next reader of the same process is the read, and a CLI that exits first
leaves its batch queued and marked. A watcher (`asyncRewake`) waits on the
inbox and wakes an idle CLI by exiting 2 when a message no batch holds is
queued. The sender then reports who reads the message (`tell.reach`):
"woken" while a watcher waits, "turn" while the last wake was for the CLI
process that still runs, else "nobody", which `tell.py` reports with exit 4.
Its probe takes no lock (`F_OFD_GETLK`), so it is one step.

**Properties.** The invariants are foreman_inbox.tla's `NoLoss` and
`DuplicatesMarked`, plus `OneReader` (a hook and a drainer never read at
once) and `NoTurnBesideLive` (no drainer runs a turn in interactive mode).
`ReportTrue`, an action property, says the sender never names a reader that
is not there: when it reports "woken" or "turn", a watcher waits or the CLI
is in a turn. `EveryMessageRead`, under `FairSpec`, says every message sent
is read, whatever the mode changes; russ need never type.

**Configurations.**

| Config | Checks |
|---|---|
| `MC_foreman_inbox_live.cfg` | the invariants, `EveryMessageRead` and `ReportTrue` |
| `MC_foreman_inbox_live_expiry_report.cfg` | `ReportTrue` with watchers that expire |
| `MC_foreman_inbox_live_reach_redelivered.cfg`, `_stop_gives`, `_told_turn` | witnesses: a batch given again marked, a Stop hook that gives, a "turn" report |
| `known_bugs/foreman_inbox_live_ackOnDeliver.cfg` | the hook deletes what it gives: `NoLoss` fails |
| `known_bugs/foreman_inbox_live_noEpoch.cfg` | a hook confirms a batch an ended CLI was given: `NoLoss` fails |
| `known_bugs/foreman_inbox_live_noLock.cfg` | a hook reads without the session lock: `OneReader` fails |
| `known_bugs/foreman_inbox_live_noWatch.cfg` | no watcher: `EveryMessageRead` fails |
| `known_bugs/foreman_inbox_live_probeLock.cfg` | the probe takes the watcher's lock, so a watcher that starts meanwhile leaves: `EveryMessageRead` fails |
| `known_bugs/foreman_inbox_live_staleFired.cfg` | a starting watcher keeps the last wake's record: `ReportTrue` fails |
| `limitations/foreman_inbox_live_expiry.cfg` | a watcher that reaches its timeout leaves an idle session nobody wakes: `EveryMessageRead` fails until russ types, and `tell.py` says so (exit 4) |

**What it does not cover.** Sends are atomic (their steps are
`foreman_inbox.tla`'s). One watcher at a time is a boolean: a second watcher
that finds the lock held leaves at once, which the tests pin. The CLI's
hook timeouts other than the watcher's, and a CLI that does not run a hook
it should, are not modelled. No trace spec replays the code
(`tools/repo_shape_models.txt`, row `tell_live_reader`).
