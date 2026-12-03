\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE foreman_inbox ----------------------------
(***************************************************************************)
(* The message path of a persistent foreman coordinator                    *)
(* (tools/agents/foreman_session.py), as a design written before its code: *)
(* formal/README-foreman-inbox.md says what it replaces and why.           *)
(*                                                                         *)
(* Each recipient has an inbox directory, a session lock and a sequence    *)
(* lock, which only senders take. A send writes its message to an unnamed  *)
(* file (open(2) O_TMPFILE, fsync). Then it takes the sequence lock,       *)
(* flock(LOCK_EX), which waits only while another send holds it for its    *)
(* claim: that send reads the persistent counter (Claim), writes it back   *)
(* one higher (Store: a temporary file, fsynced and renamed over the       *)
(* counter), links its file into the inbox under that number, linkat(2),   *)
(* fsyncs the directory (Link) and releases the lock. So the wait is never *)
(* a drainer's, but it lasts as long as the holder's fsyncs take on the    *)
(* disk. A name is never given twice, so the link cannot meet EEXIST (a    *)
(* reported bug, NoClash, not a retry; noSeqLock reaches it), and names    *)
(* order the messages in the order of their links (linkAfterUnlock breaks  *)
(* it). Then the send tries the session lock, flock(LOCK_EX|LOCK_NB): if   *)
(* it gets it, it starts a detached drainer that inherits the lock and     *)
(* returns; if not, it returns at once, since whoever holds the lock will  *)
(* see the file. No step of a send waits on the session lock or on a       *)
(* drainer.                                                                *)
(*                                                                         *)
(* The drainer loops: it lists the inbox in name order and writes the      *)
(* names to the mark file, starts one turn of the coordinator's CLI with   *)
(* every listed message (the read), deletes the messages (the ack: read is *)
(* ack, so the ack follows the read, not the turn's end), clears the mark  *)
(* and waits for the turn to end. On an empty listing it releases the lock *)
(* and lists once more: a message that landed after its last listing,      *)
(* whose send found the lock still held, is still there; if one is, it     *)
(* tries the lock again and drains, and if the try fails the new holder    *)
(* drains it.                                                              *)
(*                                                                         *)
(* The session lock is held only by a send between its try and its spawn,  *)
(* and by a drainer, so a held lock means a drain is under way. The CLI    *)
(* does not get the lock (a process its turn starts could keep it after    *)
(* the turn: the known bug lockPassed). The turn lock keeps one turn at a  *)
(* time: the drainer's child takes it, fcntl(F_SETLKW), a record lock that *)
(* survives the execve(2) of the CLI and is released when the CLI exits    *)
(* (man 2 fcntl), so the next drainer's turn waits for the old CLI (the    *)
(* known bug noTurnLock: a second turn starts beside it). The CLI is       *)
(* killed when its drainer dies (PR_SET_PDEATHSIG), but the kernel frees   *)
(* the session lock before it sends the kill, so the kill is a step of its *)
(* own, after the death (OrphanEnd); it bounds the wait (noKill: the next  *)
(* turn may wait for ever). Only drainers take the turn lock.              *)
(*                                                                         *)
(* A sender or a drainer may die at any step (MaxCrashes in all); the      *)
(* kernel releases the locks it held. A message read by a turn whose       *)
(* drainer died before the ack is read again; its name is in the mark, so  *)
(* the second read says it may repeat. A message whose send died after the *)
(* link, or whose drainer died, waits for the next lock holder: the next   *)
(* send, or Redrive, a sweep that tries the lock while messages wait.      *)
(* Without it a crash can strand a message                                 *)
(* (limitations/foreman_inbox_noRedrive.cfg).                              *)
(*                                                                         *)
(* A turn can last for hours (F534: a coordinator's turn ran 33 hours in a  *)
(* wakeup loop while its inbox grew). While a turn runs, the drainer       *)
(* lists the inbox again when it is not empty (Relist), writes the mark    *)
(* as before and writes the batch to the CLI's stdin as a stream-json user *)
(* message (Stream); the CLI echoes it (Echo) and the ack follows, so a    *)
(* message queued during a turn is read before that turn ends if the turn  *)
(* lasts. If the CLI exited after the listing (CliExit), the write fails   *)
(* and the batch starts the next turn as usual (Unstream). The known bug   *)
(* noStream reads only when the turn has ended; FairSpec with Timers, a    *)
(* turn that never ends, shows it (EveryMessageRead fails).                *)
(*                                                                         *)
(* A listing is atomic here; readdir(3) is not, but the drainer lists      *)
(* again before it releases. The listing and the mark are one step: the    *)
(* listing changes nothing, so a crash between them is a crash before the  *)
(* listing. The turn is one step that reads the messages and one that      *)
(* ends; what the coordinator does in its turn is outside the model, and   *)
(* so are the fsyncs: a host power loss is out of scope.                   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Count,       \* [Senders -> Nat]: the messages each sender sends, in turn
    Slots,       \* ids of the drainers that hold or held the lock, numbers;
                 \* free again once the drainer releases the lock or dies
    MaxCrashes,  \* crashes of senders and drainers, in all
    Redrive,     \* TRUE: a sweep tries the lock and drains while messages wait
    Timers,      \* TRUE: a turn may schedule a wakeup (ScheduleWakeup)
    Bug          \* "none", "noRecheck", "blockingSend", "noStart",
                 \* "inlineTurn", "ackFirst", "noKill", "noTurnLock",
                 \* "lockPassed", "lockNotInherited", "noMark",
                 \* "renameOverwrites", "noSeqLock", "linkAfterUnlock",
                 \* "wakeNoLock", "noStream", "closeIdle",
                 \* "noReadingWake", "taskEndKeeps", "closeBeforeTurn"

Senders == DOMAIN Count
Msgs == UNION {{<<s, i>> : i \in 1..Count[s]} : s \in Senders}
\* The counter grows once per Store step, at most once per message.
Names == 1..Cardinality(Msgs)

VARIABLES
    inbox,      \* the inbox directory: <<name, message>> pairs
    mark,       \* the mark file: the names of the batch being read
    got,        \* what the coordinator read, in order: <<message, tagged>>
                \* (tagged: the turn was told it may repeat)
    counter,    \* the counter file: the last name given
    seqHold,    \* the senders holding the sequence lock
    spc,        \* a sender's step: "idle", "seq", "count", "store", "link",
                \* "bump"
                \* (renameOverwrites), "try", "spawn", "turn" (inlineTurn:
                \* it waits for the drain), "clash" (EEXIST, reported) or
                \* "dead"
    sidx,       \* the index of a sender's current message
    spick,      \* the name a sender took from the counter
    dpc,        \* a drainer's step: "off" (none), "list", "read", "stream",
                \* "echo" (written, not yet echoed), "ack",
                \* "clear", "wait" or "release"
    batch,      \* a drainer's listing, in name order
    tags,       \* the names of its listing the old mark held
    ai,         \* how many of its batch it has deleted
    live,       \* its CLI turn runs, holding the turn lock
    closed,     \* its stdin has ended (CloseStdin); the CLI may still run
    timer,      \* "none"; "held": its CLI holds a wakeup or a background
                \* task (Schedule) until it fires or ends (Wake, WakeTurn);
                \* "due": it ended and the CLI's own turn, from the
                \* notification, has not yet ended (TurnResult); "spent"
                \* (taskEndKeeps only): it ended, no turn follows and the
                \* drainer, which looks only at a result, never ends stdin
    orphans,    \* turns still running whose drainer died, each holding the
                \* turn lock until its kill lands (OrphanEnd)
    stray,      \* lockPassed: a process a turn started holds the lock
    rechecks,   \* drainers that released the lock and list once more
    retries,    \* drainers that found a message then and try the lock
    deferred,   \* STATE.deferred exists: admission refused a batch and the
                \* messages were left queued (Defer)
    woken,      \* a Claude reading has come since the refusal (Reading)
    defers,     \* refusals so far (bounded by MaxDefers)
    sendHold,   \* the senders holding the session lock
    wakeHold,   \* wakeNoLock only: a lockless wake, "idle", "live" (its turn
                \* runs, holding no lock) or "spent" (one is modelled, F539)
    drainHold,  \* the drainers holding the session lock
    crashes,    \* crashes so far
    published,  \* ghost: the messages linked into the inbox
    returned,   \* ghost: the messages whose send returned
    prior,      \* ghost: the messages returned when a message's send began
    named       \* ghost: the name each message was linked under (0: none)

senderVars == <<spc, sidx, spick, counter, seqHold>>
drainerVars == <<dpc, batch, tags, ai, live, closed, timer>>
releasedVars == <<rechecks, retries, deferred, woken, defers>>
lockVars == <<sendHold, drainHold, wakeHold>>
ghostVars == <<published, returned, prior, named>>
vars == <<inbox, mark, got, orphans, stray, crashes, senderVars, drainerVars,
          releasedVars, lockVars, ghostVars>>

NamesIn(box) == {e[1] : e \in box}
MsgsIn(box) == {e[2] : e \in box}
\* The entries of `box` in name order (names are unique: OneMessagePerName).
Sorted(box) == [i \in 1..Cardinality(box) |->
                   CHOOSE e \in box :
                       Cardinality({f \in box : f[1] < e[1]}) = i - 1]
ReadMsgs == {got[i][1] : i \in DOMAIN got}
First(m) == CHOOSE i \in DOMAIN got :
                got[i][1] = m /\ \A j \in DOMAIN got : j < i => got[j][1] # m
Cur(s) == <<s, sidx[s]>>
\* flock(2): free when no open file of the lock is left (man 2 flock).
LockFree == sendHold = {} /\ drainHold = {} /\ ~stray
\* The turn lock: each running CLI holds it, a live drainer's or an orphan.
TurnLockFree == orphans = 0 /\ \A d \in Slots : ~live[d]
FreeSlots == {d \in Slots : dpc[d] = "off" /\ ~live[d]}
NewSlot == CHOOSE d \in FreeSlots : \A e \in FreeSlots : d <= e

Init ==
    /\ inbox = {} /\ mark = {} /\ got = <<>>
    /\ counter = 0 /\ seqHold = {}
    /\ spc = [s \in Senders |-> "idle"] /\ sidx = [s \in Senders |-> 1]
    /\ spick = [s \in Senders |-> 0]
    /\ dpc = [d \in Slots |-> "off"] /\ batch = [d \in Slots |-> <<>>]
    /\ tags = [d \in Slots |-> {}] /\ ai = [d \in Slots |-> 0]
    /\ live = [d \in Slots |-> FALSE] /\ orphans = 0 /\ stray = FALSE
    /\ closed = [d \in Slots |-> FALSE] /\ timer = [d \in Slots |-> "none"]
    /\ rechecks = 0 /\ retries = 0
    /\ deferred = FALSE /\ woken = FALSE /\ defers = 0
    /\ sendHold = {} /\ drainHold = {} /\ wakeHold = "idle" /\ crashes = 0
    /\ published = {} /\ returned = {} /\ prior = [m \in Msgs |-> {}]
    /\ named = [m \in Msgs |-> 0]

(***************************************************************************)
(* A send. Return ends it: the next message may begin. Only a send takes   *)
(* the sequence lock, and it holds it for its Claim, Store and Link alone. *)
(***************************************************************************)
Return(s) ==
    /\ returned' = returned \cup {Cur(s)}
    /\ sidx' = [sidx EXCEPT ![s] = @ + 1]
    /\ spc' = [spc EXCEPT ![s] = "idle"]

\* The message is written to an unnamed file (O_TMPFILE) and fsynced; a send
\* that dies now leaves no file.
Begin(s) ==
    /\ spc[s] = "idle" /\ sidx[s] <= Count[s]
    /\ spc' = [spc EXCEPT ![s] = "seq"]
    /\ prior' = [prior EXCEPT ![Cur(s)] = returned]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, spick, counter, seqHold, drainerVars, lockVars,
                   published, returned, named>>

\* flock(LOCK_EX) on the sequence lock: it waits while another send holds it.
\* noSeqLock: the send takes no lock and goes on.
SeqLock(s) ==
    /\ spc[s] = "seq"
    /\ IF Bug = "noSeqLock"
       THEN UNCHANGED seqHold
       ELSE seqHold = {} /\ seqHold' = {s}
    /\ spc' = [spc EXCEPT ![s] = "count"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, spick, counter, drainerVars, lockVars, ghostVars>>

\* Read the counter; the name is one higher.
Claim(s) ==
    /\ spc[s] = "count"
    /\ spick' = [spick EXCEPT ![s] = counter + 1]
    /\ spc' = [spc EXCEPT ![s] = IF Bug = "renameOverwrites" THEN "link"
                                 ELSE "store"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, counter, seqHold, drainerVars, lockVars, ghostVars>>

\* Write the name back as the counter (a temporary file, fsynced and renamed
\* over it), before the link: a send that dies after it leaves a gap, never
\* a name given twice. Without the sequence lock (noSeqLock) two sends can
\* read the same counter before either stores. renameOverwrites: the counter
\* is written after the message is in place (Bump). linkAfterUnlock: the
\* send releases the sequence lock here, before its link.
Store(s) ==
    /\ spc[s] = "store"
    /\ counter' = spick[s]
    /\ seqHold' = IF Bug = "linkAfterUnlock" THEN seqHold \ {s} ELSE seqHold
    /\ spc' = [spc EXCEPT ![s] = "link"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, spick, drainerVars, lockVars, ghostVars>>

\* linkat(2) the unnamed file to the name (through /proc/self/fd/N, man 2
\* open), fsync the directory, and release the sequence lock. EEXIST is a
\* bug the send reports (the counter gave a name twice), not a retry.
\* renameOverwrites: rename(2), which replaces a file of the same name.
Link(s) ==
    /\ spc[s] = "link"
    /\ IF spick[s] \notin NamesIn(inbox) \/ Bug = "renameOverwrites"
       THEN /\ inbox' = {e \in inbox : e[1] # spick[s]}
                        \cup {<<spick[s], Cur(s)>>}
            /\ published' = published \cup {Cur(s)}
            /\ named' = [named EXCEPT ![Cur(s)] = spick[s]]
            /\ spc' = [spc EXCEPT ![s] = IF Bug = "renameOverwrites"
                                         THEN "bump" ELSE "try"]
       ELSE /\ spc' = [spc EXCEPT ![s] = "clash"]
            /\ UNCHANGED <<inbox, published, named>>
    /\ seqHold' = IF Bug = "renameOverwrites" THEN seqHold
                  ELSE seqHold \ {s}
    /\ UNCHANGED <<releasedVars, mark, got, orphans, stray, crashes, sidx,
                   spick, counter, drainerVars, lockVars, returned, prior>>

\* renameOverwrites: write the counter, then release the sequence lock.
Bump(s) ==
    /\ spc[s] = "bump"
    /\ counter' = spick[s]
    /\ seqHold' = seqHold \ {s}
    /\ spc' = [spc EXCEPT ![s] = "try"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, spick, drainerVars, lockVars, ghostVars>>

\* flock(LOCK_EX|LOCK_NB) on the session lock. blockingSend: flock(LOCK_EX),
\* which waits, as today's foreman_session.py does. noStart: the send
\* returns even when the lock is free, so nothing starts a turn for an idle
\* recipient.
Try(s) ==
    /\ spc[s] = "try"
    /\ Bug = "blockingSend" => LockFree
    /\ IF LockFree /\ Bug # "noStart"
       THEN /\ sendHold' = sendHold \cup {s}
            /\ spc' = [spc EXCEPT ![s] = "spawn"]
            /\ UNCHANGED <<sidx, returned>>
       ELSE /\ Return(s)
            /\ UNCHANGED sendHold
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   spick, counter, seqHold, drainerVars, drainHold, wakeHold,
                   published, prior, named>>

\* Start the detached drainer, which inherits the lock (subprocess pass_fds),
\* and return. lockNotInherited: the descriptor is not passed, so the lock
\* is free once the send has returned, while the drainer runs. inlineTurn:
\* the send runs the drain itself, as today's foreman_session.py runs the
\* turn, and returns only after it (Finish).
Spawn(s) ==
    /\ spc[s] = "spawn" /\ FreeSlots # {}
    /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
    /\ sendHold' = sendHold \ {s}
    /\ drainHold' = IF Bug = "lockNotInherited" THEN drainHold
                    ELSE drainHold \cup {NewSlot}
    /\ IF Bug = "inlineTurn"
       THEN /\ spc' = [spc EXCEPT ![s] = "turn"]
            /\ UNCHANGED <<sidx, returned>>
       ELSE Return(s)
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   spick, counter, seqHold, batch, tags, ai, live, closed,
                   timer, wakeHold, published, prior, named>>

\* inlineTurn: the drain the send runs has released the lock.
Finish(s) ==
    /\ spc[s] = "turn" /\ drainHold = {}
    /\ Return(s)
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   spick, counter, seqHold, drainerVars, lockVars, published,
                   prior, named>>

\* The kernel releases the locks the send held.
CrashSender(s) ==
    /\ spc[s] \in {"seq", "count", "store", "link", "bump", "try", "spawn"}
    /\ crashes < MaxCrashes
    /\ spc' = [spc EXCEPT ![s] = "dead"]
    /\ sendHold' = sendHold \ {s}
    /\ seqHold' = seqHold \ {s}
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, sidx,
                   spick, counter, drainerVars, drainHold, wakeHold,
                   ghostVars>>

(***************************************************************************)
(* The drainer. Read is ack: the ack follows the read at once, while the   *)
(* turn runs. ackFirst: the ack comes before the read.                     *)
(***************************************************************************)
\* List the inbox; if it holds messages, write their names to the mark file
\* (temporary file, rename) and keep the names the old mark held.
List(d) ==
    /\ dpc[d] = "list"
    /\ IF inbox = {} \/ (live[d] /\ closed[d])
       THEN /\ dpc' = [dpc EXCEPT ![d] = IF live[d] THEN "wait"
                                         ELSE "release"]
            /\ UNCHANGED <<mark, batch, tags, deferred>>
       ELSE /\ batch' = [batch EXCEPT ![d] = Sorted(inbox)]
            /\ tags' = [tags EXCEPT ![d] = NamesIn(inbox) \cap mark]
            /\ mark' = NamesIn(inbox)
            /\ deferred' = FALSE
            /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "ack"
                                         ELSE IF live[d] THEN "stream"
                                         ELSE "read"]
    /\ UNCHANGED <<rechecks, retries, woken, defers, inbox, got, orphans,
                   stray, crashes, senderVars, ai, live, closed, timer,
                   lockVars, ghostVars>>

\* Admission refuses the batch the drainer listed (a pool over its budget):
\* the messages stay queued, no mark is written, and the drainer ends at
\* once, with no second listing (foreman_session.py, drain_held), leaving
\* STATE.deferred. A message that lands later finds the lock free and its
\* drainer asks admission again. At most MaxDefers refusals are modelled:
\* admission admits once a reading has changed what it sees.
MaxDefers == 1
Defer(d) ==
    /\ dpc[d] = "list" /\ inbox # {} /\ ~(live[d] /\ closed[d])
    /\ ~live[d] /\ defers < MaxDefers
    /\ deferred' = TRUE /\ woken' = FALSE /\ defers' = defers + 1
    /\ drainHold' = drainHold \ {d}
    /\ dpc' = [dpc EXCEPT ![d] = "off"]
    /\ UNCHANGED <<rechecks, retries, inbox, mark, got, orphans, stray,
                   crashes, senderVars, batch, tags, ai, live, closed, timer,
                   sendHold, wakeHold, ghostVars>>

\* A new Claude reading (dashboard_lanes.py quota, run by the 15-minute
\* systemd timer, so with no session stopping) and the sweep that follows
\* the refresh (dashboard_lanes.py sweep-deferred) re-check the deferred
\* coordinators: they sweep them. It stands for the reading and is enabled
\* whatever else is running, since a reading that only came when some
\* session stops would not come while every session is deferred. Under
\* noReadingWake nothing sweeps on it.
Reading ==
    /\ Bug # "noReadingWake"
    /\ deferred /\ ~woken /\ woken' = TRUE
    /\ UNCHANGED <<rechecks, retries, deferred, defers, inbox, mark, got,
                   orphans, stray, crashes, senderVars, drainerVars,
                   lockVars, ghostVars>>

\* The sweep that follows a reading: it tries the lock and drains the
\* deferred coordinator, whose drainer asks admission again.
WakeDeferred ==
    /\ deferred /\ woken /\ inbox # {} /\ LockFree /\ FreeSlots # {}
    /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
    /\ drainHold' = {NewSlot}
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, sendHold,
                   wakeHold, ghostVars>>

\* The drainer's child takes the turn lock, fcntl(F_SETLKW), which waits
\* while an older CLI holds it, and execs the CLI, which keeps it: record
\* locks are not inherited by fork(2) but are preserved across execve(2)
\* (man 2 fcntl), so the child takes it itself. The turn starts and reads
\* the batch; a name the old mark held is told that it may repeat (noMark:
\* never). noTurnLock: the child does not wait. lockPassed: the CLI gets
\* the session lock, and a process the turn starts keeps it for ever.
\* A drainer that dies before this step leaves no turn here; the child it
\* may leave is killed by PR_SET_PDEATHSIG or stopped by its getppid()
\* check (formal/README-foreman-inbox.md, "Decisions", the turn lock, says
\* why leaving it out changes no property).
Read(d) ==
    /\ dpc[d] = "read"
    /\ Bug = "noTurnLock" \/ TurnLockFree
    /\ stray' = (stray \/ Bug = "lockPassed")
    /\ got' = got \o [i \in DOMAIN batch[d] |->
                         <<batch[d][i][2],
                           batch[d][i][1] \in tags[d] /\ Bug # "noMark">>]
    /\ live' = [live EXCEPT ![d] = TRUE]
    /\ closed' = [closed EXCEPT ![d] = Bug \in {"noStream", "ackFirst"}]
    /\ timer' = [timer EXCEPT ![d] = "none"]
    /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "wait" ELSE "ack"]
    /\ UNCHANGED <<releasedVars, inbox, mark, orphans, crashes, senderVars,
                   batch, tags, ai, lockVars, ghostVars>>

\* The turn runs and the inbox holds a message: list it again. noStream: the
\* drainer waits for the turn to end.
Relist(d) ==
    /\ dpc[d] = "wait" /\ live[d] /\ ~closed[d] /\ inbox # {}
    /\ Bug \notin {"noStream", "ackFirst"}
    /\ dpc' = [dpc EXCEPT ![d] = "list"]
    /\ batch' = [batch EXCEPT ![d] = <<>>]
    /\ tags' = [tags EXCEPT ![d] = {}]
    /\ ai' = [ai EXCEPT ![d] = 0]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, live, closed, timer, lockVars, ghostVars>>

\* Write the batch to the running CLI's stdin as a user message: the turn
\* reads it as it would read a first prompt; a name the old mark held is
\* told that it may repeat.
Stream(d) ==
    /\ dpc[d] = "stream" /\ live[d]
    /\ dpc' = [dpc EXCEPT ![d] = "echo"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, lockVars,
                   ghostVars>>

\* The CLI echoes the message (--replay-user-messages) when its turn picks it
\* up: that is its read (got), and the ack follows.
Echo(d) ==
    /\ dpc[d] = "echo" /\ live[d]
    /\ got' = got \o [i \in DOMAIN batch[d] |->
                         <<batch[d][i][2],
                           batch[d][i][1] \in tags[d] /\ Bug # "noMark">>]
    /\ dpc' = [dpc EXCEPT ![d] = "ack"]
    /\ UNCHANGED <<releasedVars, inbox, mark, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, lockVars,
                   ghostVars>>

\* The CLI ended before the echo: the batch is not acked; the mark and the
\* inbox keep it, and the next listing reads it again as one that may repeat.
EchoLost(d) ==
    /\ dpc[d] = "echo" /\ ~live[d]
    /\ dpc' = [dpc EXCEPT ![d] = "wait"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, lockVars,
                   ghostVars>>

\* The turn ended after the listing: the write found no reader, and the
\* batch starts the next turn (Read).
Unstream(d) ==
    /\ dpc[d] = "stream" /\ ~live[d]
    /\ dpc' = [dpc EXCEPT ![d] = "read"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, lockVars,
                   ghostVars>>

\* The CLI exits with its stdin open (it crashed or was killed): it holds no
\* wakeup any more. It takes no fairness; it makes Unstream and EchoLost
\* reachable after a listing, whatever the drainer did.
CliExit(d) ==
    /\ live[d]
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ closed' = [closed EXCEPT ![d] = FALSE]
    /\ timer' = [timer EXCEPT ![d] = "none"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, lockVars, ghostVars>>

\* Delete one message of the batch, in order.
Ack(d) ==
    /\ dpc[d] = "ack"
    /\ inbox' = inbox \ {batch[d][ai[d] + 1]}
    /\ ai' = [ai EXCEPT ![d] = @ + 1]
    /\ dpc' = [dpc EXCEPT ![d] = IF ai[d] + 1 = Len(batch[d]) THEN "clear"
                                 ELSE "ack"]
    /\ UNCHANGED <<releasedVars, mark, got, orphans, stray, crashes, senderVars,
                   batch, tags, live, closed, timer, lockVars, ghostVars>>

Clear(d) ==
    /\ dpc[d] = "clear"
    /\ mark' = {}
    /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "read" ELSE "wait"]
    /\ UNCHANGED <<releasedVars, inbox, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, lockVars,
                   ghostVars>>

Wait(d) ==
    /\ dpc[d] = "wait" /\ ~live[d]
    /\ dpc' = [dpc EXCEPT ![d] = "list"]
    /\ batch' = [batch EXCEPT ![d] = <<>>]
    /\ tags' = [tags EXCEPT ![d] = {}]
    /\ ai' = [ai EXCEPT ![d] = 0]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, live, closed, timer, lockVars, ghostVars>>

\* The drainer ends the CLI's stdin at a result with nothing waiting (or
\* with a batch the CLI has not echoed): the CLI exits when its stdin ends,
\* unless it holds a wakeup (the ScheduleWakeup loop of F534), which keeps it
\* running. closeIdle: it ends stdin with a wakeup held; no message can be
\* streamed after that, and the loop does not end.
\* `timer` is anything that keeps the CLI alive with its stdin ended and
\* starts a turn later, of two kinds the code tells apart (F1078).
\* A ScheduleWakeup: the code does not see it fire. It holds once a turn
\* called a timer tool and never lets go, since no turn shows that the
\* wakeup fired (a limit of this model, which clears it at Wake).
\* A background task of the CLI (a bash command run in the background, a
\* Monitor): the stream announces it and its end, so the code sees both. The
\* system event background_tasks_changed lists the tasks running each time the
\* set changes, and the feed holds while the list is not empty, so Schedule is
\* the announcement and Wake the list that goes empty (LiveFeed.tasks). A
\* child of the CLI that is no listed task (a stdio MCP server) holds nothing.
\* Ending stdin over either is closeIdle: it stranded the queues of Church (12
\* messages) and Fagan (1), 2026-11-18 (docs/plan/followups/F1078.tsv).
\* A task that ends while the CLI is idle is followed by a turn (WakeTurn:
\* timer "due" until that turn's result, TurnResult): in 2,317 of the 2,412
\* ends recorded, the CLI's own from the notification in 2,244 and one that
\* a batch the drainer streamed started in 73
\* (docs/plan/notes/f1078-stream/captures/idle_order.txt). Or none follows
\* (Wake: the list goes empty and the code is told of no end; the recorded
\* streams hold no such list, an end came before each of the 2,412). stdin ends
\* at the result of a turn, or at the empty list when no turn follows; never
\* before that turn (TurnNotCut). closeBeforeTurn: it ends at the empty list
\* that follows an end, cutting that turn off its input. taskEndKeeps: it
\* ends stdin at a result only, so after a Wake that no turn follows nothing
\* ends it (IdleEnds). An announced end with no turn after it, on a CLI that
\* stays up, is not modelled (formal/README-foreman-inbox.md, "A CLI that is
\* never ended").
CloseStdin(d) ==
    /\ live[d] /\ ~closed[d]
    /\ (dpc[d] = "wait" /\ inbox = {}) \/ dpc[d] = "echo"
    /\ \/ Bug = "closeIdle" \/ timer[d] = "none"
       \/ Bug = "closeBeforeTurn" /\ timer[d] = "due"
    /\ closed' = [closed EXCEPT ![d] = TRUE]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, live, timer, lockVars,
                   ghostVars>>

\* The coordinator schedules a wakeup, and it fires. Only a turn whose
\* stdin is open can schedule: once the drainer ended stdin the CLI has
\* emitted its result and runs no more turns, except in the old code
\* (noStream), where stdin was a file at EOF and the loop ran on.
Schedule(d) ==
    /\ Timers /\ live[d] /\ timer[d] = "none"
    /\ ~closed[d] \/ Bug = "noStream"
    /\ timer' = [timer EXCEPT ![d] = "held"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, live, closed, lockVars,
                   ghostVars>>

Wake(d) ==
    /\ live[d] /\ timer[d] = "held"
    /\ timer' = [timer EXCEPT ![d] = IF Bug = "taskEndKeeps"
                                     THEN "spent" ELSE "none"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, live, closed, lockVars,
                   ghostVars>>

\* What was held ends and the CLI starts a turn of its own from the
\* notification: stdin stays open until that turn's result.
WakeTurn(d) ==
    /\ live[d] /\ timer[d] = "held"
    /\ timer' = [timer EXCEPT ![d] = "due"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, live, closed, lockVars,
                   ghostVars>>

\* The result of the turn the notification started.
TurnResult(d) ==
    /\ live[d] /\ timer[d] = "due"
    /\ timer' = [timer EXCEPT ![d] = "none"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, live, closed, lockVars,
                   ghostVars>>

\* The CLI's turn ends (whether it succeeded is outside the model): stdin
\* has ended and no wakeup is held.
TurnEnd(d) ==
    /\ live[d] /\ closed[d] /\ timer[d] # "held"
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ closed' = [closed EXCEPT ![d] = FALSE]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, timer, lockVars,
                   ghostVars>>

(***************************************************************************)
(* Release and the second listing. A drainer that released the lock keeps  *)
(* nothing but its step, so the released ones are counted, not named: the  *)
(* slot is free for the next holder. noRecheck: the drainer exits here.    *)
(***************************************************************************)
Release(d) ==
    /\ dpc[d] = "release"
    /\ drainHold' = drainHold \ {d}
    /\ dpc' = [dpc EXCEPT ![d] = "off"]
    /\ rechecks' = rechecks + (IF Bug = "noRecheck" THEN 0 ELSE 1)
    /\ UNCHANGED <<inbox, mark, got, orphans, stray, crashes, senderVars, batch,
                   tags, ai, live, closed, timer, retries, deferred, woken,
                   defers, sendHold, wakeHold, ghostVars>>

\* List the inbox once more; exit if it is empty.
Recheck ==
    /\ rechecks > 0
    /\ rechecks' = rechecks - 1
    /\ retries' = retries + (IF inbox = {} THEN 0 ELSE 1)
    /\ UNCHANGED <<deferred, woken, defers, inbox, mark, got, orphans, stray,
                   crashes, senderVars, drainerVars, lockVars, ghostVars>>

\* flock(LOCK_EX|LOCK_NB) again and drain; if it fails, the holder drains.
Retry ==
    /\ retries > 0
    /\ retries' = retries - 1
    /\ IF LockFree /\ FreeSlots # {}
       THEN /\ drainHold' = {NewSlot}
            /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
       ELSE UNCHANGED <<drainHold, dpc>>
    /\ UNCHANGED <<inbox, mark, got, orphans, stray, crashes, senderVars, batch,
                   tags, ai, live, closed, timer, rechecks, deferred, woken,
                   defers, sendHold, wakeHold, ghostVars>>

\* The drainer dies; the kernel closes its files, which frees the session
\* lock (exit_files), before it sends its CLI the SIGKILL (exit_notify), so
\* a running turn goes on as an orphan, holding the turn lock, until the
\* kill lands (OrphanEnd). The mark and the inbox stay.
CrashDrainer(d) ==
    /\ dpc[d] # "off" /\ crashes < MaxCrashes
    /\ dpc' = [dpc EXCEPT ![d] = "off"]
    /\ drainHold' = drainHold \ {d}
    /\ orphans' = orphans + (IF live[d] THEN 1 ELSE 0)
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ closed' = [closed EXCEPT ![d] = FALSE]
    /\ timer' = [timer EXCEPT ![d] = "none"]
    /\ batch' = [batch EXCEPT ![d] = <<>>]
    /\ tags' = [tags EXCEPT ![d] = {}]
    /\ ai' = [ai EXCEPT ![d] = 0]
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<inbox, mark, got, stray, senderVars, releasedVars, sendHold,
                   wakeHold, ghostVars>>

\* A drainer dies after its release, before or after the second listing.
CrashReleased ==
    /\ crashes < MaxCrashes
    /\ \/ rechecks > 0 /\ rechecks' = rechecks - 1 /\ UNCHANGED retries
       \/ retries > 0 /\ retries' = retries - 1 /\ UNCHANGED rechecks
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<deferred, woken, defers, inbox, mark, got, orphans, stray,
                   senderVars, drainerVars, lockVars, ghostVars>>

\* An orphan turn ends: its SIGKILL lands, or the CLI ends it first; the
\* kernel frees the turn lock. Weakly fair, for the kill, except under
\* noKill, where no kill is sent and nothing assumes the CLI ends a turn
\* whose drainer is gone.
OrphanEnd ==
    /\ orphans > 0
    /\ orphans' = orphans - 1
    /\ UNCHANGED <<releasedVars, inbox, mark, got, stray, crashes, senderVars,
                   drainerVars, lockVars, ghostVars>>

\* A sweep: a process that tries the lock while messages wait and, if it
\* gets it, drains.
RedriveStep ==
    /\ Redrive /\ inbox # {} /\ LockFree /\ FreeSlots # {}
    /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
    /\ drainHold' = {NewSlot}
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, closed, timer, sendHold,
                   wakeHold, ghostVars>>

\* The old wake (wake_orchestrator.py, F539), which exists only as the bug
\* wakeNoLock: it resumed the session with a turn of its own, taking neither
\* the session lock nor the turn lock, so it starts beside a drainer's turn,
\* and a drainer starts beside it. The wake of the code now is a send
\* (foreman_session.py STATE MESSAGE), which the Senders model: it takes no
\* turn of its own. WakeStart is therefore enabled under the bug only.
WakeStart ==
    /\ Bug = "wakeNoLock"
    /\ wakeHold = "idle"
    /\ wakeHold' = "live"
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, drainerVars, sendHold, drainHold, ghostVars>>

\* The lockless wake's turn ends. It holds no lock, so no listing follows.
WakeEnd ==
    /\ wakeHold = "live" /\ wakeHold' = "spent"
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, drainerVars, sendHold, drainHold, ghostVars>>

InSend(s) ==
    \/ SeqLock(s) \/ Claim(s) \/ Store(s) \/ Link(s) \/ Bump(s) \/ Try(s)
    \/ Spawn(s) \/ Finish(s)
SenderStep(s) == Begin(s) \/ InSend(s)
DrainerStep(d) ==
    List(d) \/ Defer(d) \/ Read(d) \/ Ack(d) \/ Clear(d) \/ Wait(d)
    \/ Release(d)
    \/ Relist(d) \/ Stream(d) \/ Unstream(d) \/ Echo(d) \/ EchoLost(d)
    \/ CloseStdin(d)
Next ==
    \/ \E s \in Senders : SenderStep(s) \/ CrashSender(s)
    \/ \E d \in Slots : DrainerStep(d) \/ TurnEnd(d) \/ CrashDrainer(d)
                         \/ Schedule(d) \/ Wake(d) \/ WakeTurn(d)
                         \/ TurnResult(d) \/ CliExit(d)
    \/ Recheck \/ Retry \/ CrashReleased \/ OrphanEnd \/ RedriveStep
    \/ WakeStart \/ WakeEnd \/ Reading \/ WakeDeferred
Spec == Init /\ [][Next]_vars
\* Every process that can take a step takes it; crashes need not happen.
\* RedriveStep stands for the calls that try the lock while messages wait
\* (formal/README-foreman-inbox.md, "The sweep"): its fairness assumes that
\* such a call comes.
FairSpec ==
    /\ Spec
    /\ \A s \in Senders : WF_vars(SenderStep(s))
    /\ \A d \in Slots : WF_vars(DrainerStep(d)) /\ WF_vars(TurnEnd(d))
                        /\ WF_vars(TurnResult(d))
    /\ WF_vars(Recheck) /\ WF_vars(Retry)
    /\ Bug # "noKill" => WF_vars(OrphanEnd)
    /\ WF_vars(RedriveStep) /\ WF_vars(WakeEnd)
    /\ WF_vars(Reading) /\ WF_vars(WakeDeferred)
\* A turn that holds a wakeup for ever (F534) is a CLI that keeps
\* rescheduling: Wake is not fair, so the wakeup may stay for ever, and
\* stdin stays open for the messages that land.

(***************************************************************************)
(* Properties. got is the one order the coordinator reads in, a total      *)
(* order while OneTurnAtATime holds. NameOrder says it is the order of the *)
(* names, which is the order of the links; RealTimeOrder that it agrees    *)
(* with the order of sends that did not overlap, whoever sent them;        *)
(* PerSenderFifo with each sender's own order.                             *)
(***************************************************************************)
SendSteps == {"seq", "count", "store", "link", "bump", "try", "spawn",
              "turn"}
TypeOK ==
    /\ inbox \subseteq Names \X Msgs /\ mark \subseteq Names
    /\ got \in Seq(Msgs \X BOOLEAN)
    /\ counter \in 0..Cardinality(Msgs) /\ seqHold \subseteq Senders
    /\ spc \in [Senders -> {"idle", "clash", "dead"} \cup SendSteps]
    /\ \A s \in Senders : sidx[s] \in 1..Count[s] + 1
    /\ spick \in [Senders -> 0..Cardinality(Msgs)]
    /\ dpc \in [Slots -> {"off", "list", "read", "stream", "echo", "ack",
                          "clear", "wait", "release"}]
    /\ \A d \in Slots : batch[d] \in Seq(Names \X Msgs)
    /\ tags \in [Slots -> SUBSET Names]
    /\ ai \in [Slots -> 0..Cardinality(Msgs)]
    /\ closed \in [Slots -> BOOLEAN]
    /\ timer \in [Slots -> {"none", "held", "due", "spent"}]
    /\ live \in [Slots -> BOOLEAN] /\ orphans \in 0..MaxCrashes
    /\ stray \in BOOLEAN
    /\ rechecks \in Nat /\ retries \in Nat
    /\ deferred \in BOOLEAN /\ woken \in BOOLEAN /\ defers \in 0..MaxDefers
    /\ sendHold \subseteq Senders /\ drainHold \subseteq Slots
    /\ wakeHold \in {"idle", "live", "spent"}
    /\ crashes \in 0..MaxCrashes
    /\ published \subseteq Msgs /\ returned \subseteq published
    /\ prior \in [Msgs -> SUBSET Msgs]
    /\ named \in [Msgs -> 0..Cardinality(Msgs)]
OneMessagePerName == \A e, f \in inbox : e[1] = f[1] => e = f
\* flock(LOCK_EX) on the sequence lock: one holder at a time.
OneSeqHolder == Cardinality(seqHold) <= 1
\* A link never meets EEXIST: the counter never gives a name twice.
NoClash == \A s \in Senders : spc[s] # "clash"
\* The messages of the batches of drainers that have not died: ackFirst's
\* deleted batch is still the drainer's until it dies.
Held == UNION {{batch[d][i][2] : i \in DOMAIN batch[d]} :
                  d \in {e \in Slots : dpc[e] # "off"}}
\* No loss: a linked message is in the inbox, read, or in a live batch.
NoLoss == published \subseteq MsgsIn(inbox) \cup ReadMsgs \cup Held
NoDuplicate == \A i, j \in DOMAIN got : i < j => got[i][1] # got[j][1]
\* With crashes: a message read again is read as one that may repeat.
DuplicatesMarked == \A i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1] => got[j][2]
PerSenderFifo == \A s \in Senders : \A i, j \in 1..Count[s] :
    i < j /\ <<s, j>> \in ReadMsgs =>
        <<s, i>> \in ReadMsgs /\ First(<<s, i>>) < First(<<s, j>>)
RealTimeOrder == \A y \in ReadMsgs : \A x \in prior[y] :
                     x \in ReadMsgs /\ First(x) < First(y)
NameOrder == \A x, y \in ReadMsgs : named[x] < named[y] => First(x) < First(y)
OneTurnAtATime == Cardinality({d \in Slots : live[d]}) + orphans
                      + (IF wakeHold = "live" THEN 1 ELSE 0) <= 1
\* A turn runs only while its drainer holds the lock.
TurnHoldsLock == \A d \in Slots : live[d] => d \in drainHold
\* A send waits on nothing but the sequence lock while another send holds
\* it. The holder's own steps (Claim, Store, Link, Bump) wait on no lock or
\* process, so that wait lasts as long as their system calls, the fsyncs of
\* the counter and the directory included, take on the disk. No step waits
\* on the session lock or on a drainer.
SendNeverBlocks == \A s \in Senders :
                       spc[s] \in SendSteps =>
                           \/ ENABLED InSend(s)
                           \/ spc[s] = "seq" /\ seqHold # {}
\* Without a crash, no message waits once no send and no drainer runs.
Quiet == /\ \A s \in Senders : spc[s] \in {"idle", "clash", "dead"}
         /\ \A d \in Slots : dpc[d] = "off" /\ wakeHold # "live"
         /\ rechecks = 0 /\ retries = 0
NothingStranded == crashes = 0 /\ Quiet => inbox = {} \/ deferred
\* A task that ended with no turn after it leaves no CLI with its stdin open
\* and no way to end it: a drainer that stays idle for ever with nothing held
\* ends its CLI (F1078). A property, not an invariant: a live CLI whose
\* stdin is open, with nothing to read and nothing held, does not stay so for
\* ever (the fair CloseStdin ends it). "spent" is the wakeup the old code
\* never saw end.
IdleEnds == \A d \in Slots :
    ~<>[](live[d] /\ ~closed[d] /\ dpc[d] = "wait" /\ inbox = {}
          /\ timer[d] \in {"none", "spent"})
\* The turn a task's notification starts is not cut off its input: stdin is
\* not ended while that turn is due (closeBeforeTurn).
TurnNotCut == \A d \in Slots : ~(closed[d] /\ timer[d] = "due")
\* A refused batch is not stranded: a reading sweeps it.
DeferredIsWoken == deferred ~> ~deferred
EveryMessageRead == \A m \in Msgs : m \in published ~> m \in ReadMsgs
\* A witness: it says a message is never read again as one that may repeat;
\* its test expects TLC to find that it is.
ReachRedelivered == ~\E i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1] /\ got[j][2]
\* A witness: it says no CLI is gone when its batch is to be written; its
\* test expects TLC to find that one is (Unstream).
ReachUnstream == \A d \in Slots : ~(dpc[d] = "stream" /\ ~live[d])
=============================================================================
