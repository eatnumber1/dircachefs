\* SPDX-License-Identifier: MIT
---------------------------- MODULE foreman_inbox ----------------------------
(***************************************************************************)
(* The message path of a persistent foreman coordinator                    *)
(* (tools/agents/foreman_session.py), as a design written before its code: *)
(* formal/README-foreman-inbox.md says what it replaces and why.           *)
(*                                                                         *)
(* Each recipient has an inbox directory and a lock file. A send writes    *)
(* its message to a temporary file and claims the next name by link(2),    *)
(* which fails with EEXIST if the name is taken (then it lists again). The *)
(* name is one more than the highest name it listed, so names order the    *)
(* messages. Then the send tries the lock, flock(LOCK_EX|LOCK_NB): if it   *)
(* gets it, it starts a detached drainer that inherits the lock and        *)
(* returns; if not, it returns at once, since whoever holds the lock will  *)
(* see the file. No step of a send waits on the lock.                      *)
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
(* The lock is held only by a send between its try and its spawn, and by   *)
(* a drainer, so a held lock means a drain is under way. The CLI does not  *)
(* get the lock (a process its turn starts could keep it after the turn:   *)
(* the known bug lockPassed), and it is killed when its drainer dies, so   *)
(* no turn outlives its drainer (noKill: a second turn starts beside it).  *)
(*                                                                         *)
(* A sender or a drainer may die at any step (MaxCrashes in all). A        *)
(* message read by a turn whose drainer died before the ack is read again; *)
(* its name is in the mark, so the second read says it may repeat. A       *)
(* message whose send died after the link, or whose drainer died, waits    *)
(* for the next lock holder: the next send, or Redrive, a sweep that tries *)
(* the lock while messages wait. Without it a crash can strand a message   *)
(* (limitations/foreman_inbox_noRedrive.cfg).                              *)
(*                                                                         *)
(* A listing is atomic here; readdir(3) is not, but the names a send picks *)
(* are claimed by link(2), and the drainer lists again before it releases. *)
(* The listing and the mark are one step: the listing changes nothing, so  *)
(* a crash between them is a crash before the listing. The turn is one     *)
(* step that reads the messages and one that ends; what the coordinator    *)
(* does in its turn is outside the model, and so are the fsyncs: a host    *)
(* power loss is out of scope.                                             *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Count,       \* [Senders -> Nat]: the messages each sender sends, in turn
    Slots,       \* ids of the drainers that hold or held the lock, numbers;
                 \* free again once the drainer releases the lock or dies
    MaxCrashes,  \* crashes of senders and drainers, in all
    Redrive,     \* TRUE: a sweep tries the lock and drains while messages wait
    Bug          \* "none", "noRecheck", "blockingSend", "noStart",
                 \* "inlineTurn", "ackFirst", "noKill", "lockPassed",
                 \* "noMark", "renameOverwrites"

Senders == DOMAIN Count
Msgs == UNION {{<<s, i>> : i \in 1..Count[s]} : s \in Senders}
\* A name is at most the number of links made so far, so at most |Msgs|.
Names == 1..Cardinality(Msgs)

VARIABLES
    inbox,      \* the inbox directory: <<name, message>> pairs
    mark,       \* the mark file: the names of the batch being read
    got,        \* what the coordinator read, in order: <<message, tagged>>
                \* (tagged: the turn was told it may repeat)
    spc,        \* a sender's step: "idle", "pick", "link", "try", "spawn",
                \* "turn" (inlineTurn: it waits for the drain) or "dead"
    sidx,       \* the index of a sender's current message
    spick,      \* the name a sender picked
    dpc,        \* a drainer's step: "off" (none), "list", "read", "ack",
                \* "clear", "wait" or "release"
    batch,      \* a drainer's listing, in name order
    tags,       \* the names of its listing the old mark held
    ai,         \* how many of its batch it has deleted
    live,       \* its CLI turn runs
    orphans,    \* noKill: turns still running whose drainer died
    stray,      \* lockPassed: a process a turn started holds the lock
    rechecks,   \* drainers that released the lock and list once more
    retries,    \* drainers that found a message then and try the lock
    sendHold,   \* the senders holding the lock
    drainHold,  \* the drainers holding the lock
    crashes,    \* crashes so far
    published,  \* ghost: the messages linked into the inbox
    returned,   \* ghost: the messages whose send returned
    prior       \* ghost: the messages returned when a message's send began

senderVars == <<spc, sidx, spick>>
drainerVars == <<dpc, batch, tags, ai, live>>
releasedVars == <<rechecks, retries>>
lockVars == <<sendHold, drainHold>>
ghostVars == <<published, returned, prior>>
vars == <<inbox, mark, got, orphans, stray, crashes, senderVars, drainerVars,
          releasedVars, lockVars, ghostVars>>

NamesIn(box) == {e[1] : e \in box}
MsgsIn(box) == {e[2] : e \in box}
MaxName(box) == IF box = {} THEN 0
                ELSE CHOOSE n \in NamesIn(box) : \A k \in NamesIn(box) : k <= n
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
FreeSlots == {d \in Slots : dpc[d] = "off" /\ ~live[d]}
NewSlot == CHOOSE d \in FreeSlots : \A e \in FreeSlots : d <= e

Init ==
    /\ inbox = {} /\ mark = {} /\ got = <<>>
    /\ spc = [s \in Senders |-> "idle"] /\ sidx = [s \in Senders |-> 1]
    /\ spick = [s \in Senders |-> 0]
    /\ dpc = [d \in Slots |-> "off"] /\ batch = [d \in Slots |-> <<>>]
    /\ tags = [d \in Slots |-> {}] /\ ai = [d \in Slots |-> 0]
    /\ live = [d \in Slots |-> FALSE] /\ orphans = 0 /\ stray = FALSE
    /\ rechecks = 0 /\ retries = 0
    /\ sendHold = {} /\ drainHold = {} /\ crashes = 0
    /\ published = {} /\ returned = {} /\ prior = [m \in Msgs |-> {}]

(***************************************************************************)
(* A send. Return ends it: the next message may begin.                     *)
(***************************************************************************)
Return(s) ==
    /\ returned' = returned \cup {Cur(s)}
    /\ sidx' = [sidx EXCEPT ![s] = @ + 1]
    /\ spc' = [spc EXCEPT ![s] = "idle"]

Begin(s) ==
    /\ spc[s] = "idle" /\ sidx[s] <= Count[s]
    /\ spc' = [spc EXCEPT ![s] = "pick"]
    /\ prior' = [prior EXCEPT ![Cur(s)] = returned]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, spick, drainerVars, lockVars, published, returned>>

\* List the inbox; the temporary file is already written and fsynced.
Pick(s) ==
    /\ spc[s] = "pick"
    /\ spick' = [spick EXCEPT ![s] = MaxName(inbox) + 1]
    /\ spc' = [spc EXCEPT ![s] = "link"]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   sidx, drainerVars, lockVars, ghostVars>>

\* link(2) the temporary file to the name, then fsync the directory. On
\* EEXIST, list again. renameOverwrites: rename(2) instead, which replaces.
Link(s) ==
    /\ spc[s] = "link"
    /\ IF spick[s] \notin NamesIn(inbox) \/ Bug = "renameOverwrites"
       THEN /\ inbox' = {e \in inbox : e[1] # spick[s]}
                        \cup {<<spick[s], Cur(s)>>}
            /\ published' = published \cup {Cur(s)}
            /\ spc' = [spc EXCEPT ![s] = "try"]
       ELSE /\ spc' = [spc EXCEPT ![s] = "pick"]
            /\ UNCHANGED <<inbox, published>>
    /\ UNCHANGED <<releasedVars, mark, got, orphans, stray, crashes, sidx,
                   spick, drainerVars, lockVars, returned, prior>>

\* flock(LOCK_EX|LOCK_NB). blockingSend: flock(LOCK_EX), which waits, as
\* today's foreman_session.py does. noStart: the send returns even when the
\* lock is free, so nothing starts a turn for an idle recipient.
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
                   spick, drainerVars, drainHold, published, prior>>

\* Start the detached drainer, which inherits the lock, and return.
\* inlineTurn: the send runs the drain itself, as today's
\* foreman_session.py runs the turn, and returns only after it (Finish).
Spawn(s) ==
    /\ spc[s] = "spawn" /\ FreeSlots # {}
    /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
    /\ sendHold' = sendHold \ {s}
    /\ drainHold' = drainHold \cup {NewSlot}
    /\ IF Bug = "inlineTurn"
       THEN /\ spc' = [spc EXCEPT ![s] = "turn"]
            /\ UNCHANGED <<sidx, returned>>
       ELSE Return(s)
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   spick, batch, tags, ai, live, published, prior>>

\* inlineTurn: the drain the send runs has released the lock.
Finish(s) ==
    /\ spc[s] = "turn" /\ drainHold = {}
    /\ Return(s)
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   spick, drainerVars, lockVars, published, prior>>

CrashSender(s) ==
    /\ spc[s] \in {"pick", "link", "try", "spawn"} /\ crashes < MaxCrashes
    /\ spc' = [spc EXCEPT ![s] = "dead"]
    /\ sendHold' = sendHold \ {s}
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, sidx, spick,
                   drainerVars, drainHold, ghostVars>>

(***************************************************************************)
(* The drainer. Read is ack: the ack follows the read at once, while the   *)
(* turn runs. ackFirst: the ack comes before the read.                     *)
(***************************************************************************)
\* List the inbox; if it holds messages, write their names to the mark file
\* (temporary file, rename) and keep the names the old mark held.
List(d) ==
    /\ dpc[d] = "list"
    /\ IF inbox = {}
       THEN /\ dpc' = [dpc EXCEPT ![d] = "release"]
            /\ UNCHANGED <<mark, batch, tags>>
       ELSE /\ batch' = [batch EXCEPT ![d] = Sorted(inbox)]
            /\ tags' = [tags EXCEPT ![d] = NamesIn(inbox) \cap mark]
            /\ mark' = NamesIn(inbox)
            /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "ack"
                                         ELSE "read"]
    /\ UNCHANGED <<releasedVars, inbox, got, orphans, stray, crashes,
                   senderVars, ai, live, lockVars, ghostVars>>

\* The turn starts and reads the batch; a name the old mark held is told
\* that it may repeat (noMark: never). lockPassed: the CLI gets the lock,
\* and a process the turn starts keeps it for ever.
Read(d) ==
    /\ dpc[d] = "read"
    /\ stray' = (stray \/ Bug = "lockPassed")
    /\ got' = got \o [i \in DOMAIN batch[d] |->
                         <<batch[d][i][2],
                           batch[d][i][1] \in tags[d] /\ Bug # "noMark">>]
    /\ live' = [live EXCEPT ![d] = TRUE]
    /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "wait" ELSE "ack"]
    /\ UNCHANGED <<releasedVars, inbox, mark, orphans, crashes, senderVars,
                   batch, tags, ai, lockVars, ghostVars>>

\* Delete one message of the batch, in order.
Ack(d) ==
    /\ dpc[d] = "ack"
    /\ inbox' = inbox \ {batch[d][ai[d] + 1]}
    /\ ai' = [ai EXCEPT ![d] = @ + 1]
    /\ dpc' = [dpc EXCEPT ![d] = IF ai[d] + 1 = Len(batch[d]) THEN "clear"
                                 ELSE "ack"]
    /\ UNCHANGED <<releasedVars, mark, got, orphans, stray, crashes, senderVars,
                   batch, tags, live, lockVars, ghostVars>>

Clear(d) ==
    /\ dpc[d] = "clear"
    /\ mark' = {}
    /\ dpc' = [dpc EXCEPT ![d] = IF Bug = "ackFirst" THEN "read" ELSE "wait"]
    /\ UNCHANGED <<releasedVars, inbox, got, orphans, stray, crashes,
                   senderVars, batch, tags, ai, live, lockVars, ghostVars>>

Wait(d) ==
    /\ dpc[d] = "wait" /\ ~live[d]
    /\ dpc' = [dpc EXCEPT ![d] = "list"]
    /\ batch' = [batch EXCEPT ![d] = <<>>]
    /\ tags' = [tags EXCEPT ![d] = {}]
    /\ ai' = [ai EXCEPT ![d] = 0]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, live, lockVars, ghostVars>>

\* The CLI's turn ends (whether it succeeded is outside the model).
TurnEnd(d) ==
    /\ live[d]
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, lockVars, ghostVars>>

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
                   tags, ai, live, retries, sendHold, ghostVars>>

\* List the inbox once more; exit if it is empty.
Recheck ==
    /\ rechecks > 0
    /\ rechecks' = rechecks - 1
    /\ retries' = retries + (IF inbox = {} THEN 0 ELSE 1)
    /\ UNCHANGED <<inbox, mark, got, orphans, stray, crashes, senderVars,
                   drainerVars, lockVars, ghostVars>>

\* flock(LOCK_EX|LOCK_NB) again and drain; if it fails, the holder drains.
Retry ==
    /\ retries > 0
    /\ retries' = retries - 1
    /\ IF LockFree /\ FreeSlots # {}
       THEN /\ drainHold' = {NewSlot}
            /\ dpc' = [dpc EXCEPT ![NewSlot] = "list"]
       ELSE UNCHANGED <<drainHold, dpc>>
    /\ UNCHANGED <<inbox, mark, got, orphans, stray, crashes, senderVars, batch,
                   tags, ai, live, rechecks, sendHold, ghostVars>>

\* The drainer dies, and its CLI is killed with it (PR_SET_PDEATHSIG); the
\* mark and the inbox stay. noKill: its turn runs on.
CrashDrainer(d) ==
    /\ dpc[d] # "off" /\ crashes < MaxCrashes
    /\ dpc' = [dpc EXCEPT ![d] = "off"]
    /\ drainHold' = drainHold \ {d}
    /\ orphans' = orphans + (IF live[d] /\ Bug = "noKill" THEN 1 ELSE 0)
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ batch' = [batch EXCEPT ![d] = <<>>]
    /\ tags' = [tags EXCEPT ![d] = {}]
    /\ ai' = [ai EXCEPT ![d] = 0]
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<inbox, mark, got, stray, senderVars, releasedVars, sendHold,
                   ghostVars>>

\* A drainer dies after its release, before or after the second listing.
CrashReleased ==
    /\ crashes < MaxCrashes
    /\ \/ rechecks > 0 /\ rechecks' = rechecks - 1 /\ UNCHANGED retries
       \/ retries > 0 /\ retries' = retries - 1 /\ UNCHANGED rechecks
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<inbox, mark, got, orphans, stray, senderVars, drainerVars,
                   lockVars, ghostVars>>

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
                   senderVars, batch, tags, ai, live, sendHold, ghostVars>>

InSend(s) == Pick(s) \/ Link(s) \/ Try(s) \/ Spawn(s) \/ Finish(s)
SenderStep(s) == Begin(s) \/ InSend(s)
DrainerStep(d) ==
    List(d) \/ Read(d) \/ Ack(d) \/ Clear(d) \/ Wait(d) \/ Release(d)
Next ==
    \/ \E s \in Senders : SenderStep(s) \/ CrashSender(s)
    \/ \E d \in Slots : DrainerStep(d) \/ TurnEnd(d) \/ CrashDrainer(d)
    \/ Recheck \/ Retry \/ CrashReleased \/ OrphanEnd \/ RedriveStep
Spec == Init /\ [][Next]_vars
\* Every process that can take a step takes it; crashes need not happen.
FairSpec ==
    /\ Spec
    /\ \A s \in Senders : WF_vars(SenderStep(s))
    /\ \A d \in Slots : WF_vars(DrainerStep(d)) /\ WF_vars(TurnEnd(d))
    /\ WF_vars(Recheck) /\ WF_vars(Retry)
    /\ WF_vars(OrphanEnd) /\ WF_vars(RedriveStep)

(***************************************************************************)
(* Properties. got is the one order the coordinator reads in, a total      *)
(* order while OneTurnAtATime holds; RealTimeOrder says it agrees with     *)
(* the order of sends that did not overlap, PerSenderFifo with each        *)
(* sender's own order.                                                     *)
(***************************************************************************)
TypeOK ==
    /\ inbox \subseteq Names \X Msgs /\ mark \subseteq Names
    /\ got \in Seq(Msgs \X BOOLEAN)
    /\ spc \in [Senders -> {"idle", "pick", "link", "try", "spawn", "turn",
                            "dead"}]
    /\ \A s \in Senders : sidx[s] \in 1..Count[s] + 1
    /\ spick \in [Senders -> 0..Cardinality(Msgs)]
    /\ dpc \in [Slots -> {"off", "list", "read", "ack", "clear", "wait",
                          "release"}]
    /\ \A d \in Slots : batch[d] \in Seq(Names \X Msgs)
    /\ tags \in [Slots -> SUBSET Names]
    /\ ai \in [Slots -> 0..Cardinality(Msgs)]
    /\ live \in [Slots -> BOOLEAN] /\ orphans \in 0..MaxCrashes
    /\ stray \in BOOLEAN
    /\ rechecks \in Nat /\ retries \in Nat
    /\ sendHold \subseteq Senders /\ drainHold \subseteq Slots
    /\ crashes \in 0..MaxCrashes
    /\ published \subseteq Msgs /\ returned \subseteq published
    /\ prior \in [Msgs -> SUBSET Msgs]
OneMessagePerName == \A e, f \in inbox : e[1] = f[1] => e = f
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
OneTurnAtATime == Cardinality({d \in Slots : live[d]}) + orphans <= 1
\* A turn runs only while its drainer holds the lock.
TurnHoldsLock == \A d \in Slots : live[d] => d \in drainHold
\* No step of a send waits: whatever step a send is at can be taken now.
SendNeverBlocks == \A s \in Senders :
                       spc[s] \in {"pick", "link", "try", "spawn", "turn"} =>
                           ENABLED InSend(s)
\* Without a crash, no message waits once no send and no drainer runs.
Quiet == /\ \A s \in Senders : spc[s] \in {"idle", "dead"}
         /\ \A d \in Slots : dpc[d] = "off"
         /\ rechecks = 0 /\ retries = 0
NothingStranded == crashes = 0 /\ Quiet => inbox = {}
EveryMessageRead == \A m \in Msgs : m \in published ~> m \in ReadMsgs
\* A witness: it says a message is never read again as one that may repeat;
\* its test expects TLC to find that it is.
ReachRedelivered == ~\E i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1] /\ got[j][2]
=============================================================================
