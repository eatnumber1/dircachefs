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
7. [Open questions for the Python step](#open-questions-for-the-python-step)

## What it models

One recipient, with an inbox directory and a lock file. Senders (`Count`: "a"
sends two messages, "b" one) send one message at a time:

1. `Begin`, `Pick`: write the message to a temporary file (fsynced), list the
   inbox and pick one more than the highest name listed.
2. `Link`: `link(2)` the temporary file to that name and fsync the directory.
   If the name is taken (`EEXIST`), list again.
3. `Try`: `flock(LOCK_EX|LOCK_NB)` on the lock file. If the lock is held, the
   send returns: the holder will see the file.
4. `Spawn`: if it got the lock, start a detached drainer, which inherits the
   lock, and return.

The drainer, while it holds the lock:

1. `List`: list the inbox in name order. If it holds messages, write their
   names to the mark file, keeping the names the old mark held.
2. `Read`: start one turn of the coordinator's CLI with every listed message.
   This is the read. A message whose name the old mark held is told that it
   may repeat.
3. `Ack`, one message at a time: delete the messages. Read is ack (russ's
   ruling), so the ack follows the read at once, while the turn runs.
4. `Clear` the mark, and `Wait` for the turn to end (`TurnEnd`). Then list
   again.
5. On an empty listing: `Release` the lock, then `Recheck`: list once more.
   If a message is there, `Retry`: try the lock again and drain. If the try
   fails, the new holder drains it.

The CLI does not get the lock, and it is killed when its drainer dies, so no
turn outlives its drainer.

A sender or a drainer may die at any step (`CrashSender`, `CrashDrainer`,
`CrashReleased`; `MaxCrashes` in all). `RedriveStep` is a sweep: a process that
tries the lock while messages wait, and drains if it gets it.

Drainers are processes; a slot (`Slots`) names the one that holds the lock.
Only a lock holder has one: a drainer that released the lock keeps nothing but
its step, so the released ones are counted (`rechecks`, `retries`), not named.
One slot is enough, and `SendNeverBlocks` would fail if a send that got the
lock found none free. (With named drainers, four slots ran out in the crash
configuration: drainers that had released the lock lingered at their
re-checks.)

## Decisions

**The order of names: a claim by `link(2)`, one more than the highest name
listed.** `link(2)` fails with `EEXIST` if the new path exists (`man 2 link`).
`rename(2)` atomically replaces it (`man 2 rename`), so two sends that pick the
same name would lose one message: the known bug `renameOverwrites`. The claim
is lock-free: an `EEXIST` means another send's link succeeded. Names need no
clock. A name stays taken until the drainer deletes its message after reading
it, so a name used again after an ack cannot be confused with the old one. A
send that begins after another returned lists that message, or it has already
been read, so it picks a higher name: `RealTimeOrder`. The other candidate, a
nanosecond timestamp and a pid, needs a clock that never goes back.
`CLOCK_REALTIME` can be stepped back. `CLOCK_MONOTONIC` restarts at boot, so a
message kept over a reboot would sort after newer ones.

The re-pick after `EEXIST` is a retry loop under
[no retry loops](/docs/rules/style/no-retry-loops.md), and the Python step
needs russ's approval for it. What bounds it: each `EEXIST` is another send's
link that succeeded at the name picked, so a send re-picks at most once for
each link another send makes while it runs. A first attempt that cannot fail
this way needs either a lock held while the name is picked, which
`SendNeverBlocks` forbids, or the timestamp names above, at the cost of their
clock.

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
must be idempotent. A false mark (the drainer died after the mark but before
the read) only says "may".

**The CLI does not get the lock, and it dies with its drainer.** A `flock`
belongs to the open file description: descriptors duplicated by `fork(2)` or
`dup(2)` share it, and it is released when all of them have been closed
(`man 2 flock`). A lock passed to the CLI reaches whatever its turn starts in
the background, which keeps it after the turn; then every send and re-check
finds it busy and nobody drains: the known bug `lockPassed`. So the model
assumes that a held lock means a drain is under way (`TurnHoldsLock`: a turn
runs only while its drainer holds the lock). The CLI is killed when its
drainer dies (`PR_SET_PDEATHSIG`, `man 2 prctl`); a CLI that outlived its
drainer would run beside the next drainer's turn on the same session: the
known bug `noKill`, where `OneTurnAtATime` fails.

**The second listing after the release.** Between the drainer's last listing
and its release, a send can link a message and find the lock still held. That
send returns, and without a second listing nobody comes for the message (the
lost wake): the known bug `noRecheck`, where `NothingStranded` fails.

**The sweep.** A send that dies between its link and its lock attempt, a
drainer that dies, or a turn whose drainer died leaves a message that only a
later lock holder reads: the next send or a sweep. Without one the message can
wait for ever. That is the limitation `noRedrive`, where `EveryMessageRead`
fails.

## Properties

| Property | Says | Checked by |
|---|---|---|
| `NoLoss` | a linked message is in the inbox, read, or a live drainer's | all |
| `NoDuplicate` | no message is read twice | the crash-free ones |
| `DuplicatesMarked` | a message read again is told it may repeat | all |
| `PerSenderFifo` | a sender's messages are read in its order | all |
| `RealTimeOrder` | a message whose send returned before another's began is read first | all |
| `OneTurnAtATime` | at most one turn runs (so `got` is one total order) | all |
| `TurnHoldsLock` | a turn runs only while its drainer holds the lock | all |
| `SendNeverBlocks` | whatever step a send is at can be taken now | all |
| `NothingStranded` | with no crash, no message waits once no send and no drainer runs | all |
| `OneMessagePerName`, `TypeOK` | the shapes | all |
| `EveryMessageRead` | every linked message is read, under weak fairness of every process | `MC_foreman_inbox{,_crash}.cfg` |

`got`, the sequence of what the coordinator read, is the total order per
recipient; `OneTurnAtATime` keeps it one sequence.

## Configurations and known bugs

From TLC, 2026-11-01:

- `MC_foreman_inbox.cfg`: no crash. 16,683 distinct states (41,105 generated,
  depth 43), 18 s on one worker.
- `MC_foreman_inbox_crash.cfg`: one crash at any step, with the sweep.
  345,955 distinct states (1,120,056 generated, depth 57), 3.5 minutes on one
  worker.

Each known bug has the configuration of the same constants as its control:

- `blockingSend`: the send waits on `flock(LOCK_EX)`, as today.
  `SendNeverBlocks` fails.
- `inlineTurn`: the send that gets the lock runs the drain itself and returns
  after it, as today's sender runs the turn. `SendNeverBlocks` fails.
- `noStart`: a send that gets the lock of an idle recipient returns without
  starting a drainer. `NothingStranded` fails.
- `noRecheck`: the drainer exits at its release. `NothingStranded` fails.
- `renameOverwrites`: the name is claimed by `rename(2)`. `NoLoss` fails.
- `ackFirst` (one crash): the batch is deleted before the turn reads it, and
  the drainer dies between the two. `NoLoss` fails, with `crashes = 1`:
  `MC_foreman_inbox_ackfirst_nocrash.cfg` runs `ackFirst` with no crash and
  every invariant holds, since the deleted batch is the drainer's until it
  dies.
- `noKill` (one crash): the CLI is not killed when its drainer dies.
  `OneTurnAtATime` fails.
- `lockPassed`: the CLI gets the lock, and a process its turn starts keeps it.
  `NothingStranded` fails.
- `noMark` (one crash): no mark file. `DuplicatesMarked` fails.

`limitations/foreman_inbox_noRedrive.cfg` is one crash with no sweep:
`EveryMessageRead` fails. The witness `MC_foreman_inbox_reach_redelivered.cfg`
says a message is never read again as one that may repeat, and TLC finds that
it is. The synthetic trace `Drain` walks a send that returns busy and a
re-check that drains a message, and `BusyRetry` a retry that finds the lock
held by the drainer a send started, so the controls do not pass for want of
those paths.

## What it does not cover

- **Power loss.** The model's crashes are process deaths. A host power loss
  needs the fsyncs: the temporary file's before the link, the directory's
  after the link (a send returns only after it), after the mark and after the
  unlinks. An ack lost to a power loss reads its message again, marked only if
  the mark survived too.
- **A CLI that fails before it reads.** `Read` always succeeds. A CLI that
  cannot start the turn must leave the messages for the next listing (no ack),
  and a CLI that never starts one keeps them for ever. Neither is modelled.
- **What the turn does.** Its success, its output and its failure after the
  read are outside the model. Under read is ack, a failed turn's messages are
  not read again.
- **`readdir(3)`.** A listing is atomic here. A real one may miss a name linked
  during it; a send that misses a name is caught by `EEXIST`, and a drainer that
  misses one lists again before it releases the lock.
- **More than one recipient.** Each recipient has its own inbox and lock, so
  recipients do not interact.
- **The bootstrap.** A new coordinator's first turn learns its session id
  (`foreman_session.py`, the `READY` turn). In the inbox that turn is the first
  drainer's.

## Trace validation

`ForemanInboxTrace.tla` replays events `<<action, process, argument>>`, one per
step, with no hidden step between them. The process is a sender (a string) or
a drainer's slot (a number). A retry or a sweep is named by the slot it takes,
0 if it takes none; a released drainer is 0 (they are not named). No code
emits the events yet.
`MCforemanInboxTrace.tla` holds synthetic traces written by hand: `Drain`,
`BusyRetry` and `CrashRedelivery` replay, and `AckAfterTurn`, today's delete
after the turn's end, is rejected. The Python step emits the events, and its
traces replace these.

| Event | Step | Argument |
|---|---|---|
| `begin` | `Begin` | |
| `pick` | `Pick` | the name picked |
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
| `redrive` | `RedriveStep`, named by the slot it takes | |

## Open questions for the Python step

1. **The retry loop.** Does russ approve the re-pick after `EEXIST`
   ([Decisions](#decisions)), or choose the timestamp names?
2. **The read.** Which event of each CLI (claude, agy, opencode) says that the
   turn has its prompt, so that the ack follows it and a CLI that failed
   before it leaves the messages?
3. **The sweep.** Who tries the lock when no send comes: every
   `foreman_session.py` call (a send already does), the foreman at a job's
   start and end, or `wake_orchestrator.py`? How often?
4. **The lock fd.** The descriptor reaches the detached drainer and then the
   CLI through `subprocess.Popen(pass_fds=...)` (`os.open` makes a descriptor
   that is not inheritable: `os.get_inheritable` returns False). The drainer
   detaches with `start_new_session`, and the sender closes its copy.
5. **Temporary files.** A send that dies before its link leaves its temporary
   file. Where do they live (outside the inbox's names), and who removes them?
6. **The mark and the text.** What are the mark file's format and the words
   that tell the coordinator a message may repeat? Message ids in the text
   would let it recognize the repeat.
7. **Names.** Zero-padded decimal, so that a sorted listing is numeric order,
   or parsed integers.
8. **The caller.** A send now returns before the message is read. Does any
   caller rely on today's exit status of the turn (`wake_orchestrator.py`, the
   foreman's notices)? How does a failed turn get reported?
9. **Migration.** What happens to the messages in an existing
   `<state>.pending.jsonl` when the inbox replaces it?
