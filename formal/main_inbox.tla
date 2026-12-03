\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE main_inbox ------------------------------
(***************************************************************************)
(* F972: the message path to Main's session, as                            *)
(* tools/agents/tell.py and tools/agents/wake_orchestrator.py build it     *)
(* (docs/plan/notes/f972-main-inbox.md, "Model").                          *)
(*                                                                         *)
(* Main's inbox works as a foreman's (formal/foreman_inbox.tla): a sender  *)
(* links its message into the inbox, tries the drainer's lock without      *)
(* blocking, starts a drainer with it when it is free, and returns. The    *)
(* drainer lists the inbox, sends the batch through the switch route,      *)
(* deletes it once the send succeeds and lists again; on an empty listing  *)
(* it releases the lock and relists, and takes the lock again if a message *)
(* came (formal/foreman_inbox.tla's Relist). A send can fail (the drainer  *)
(* exits and the files stay), the drainer can die at any of its steps,     *)
(* between its send and its delete too (the next drainer sends the batch   *)
(* again: at least once), a sender's drainer can fail to start or the      *)
(* sender die between its link and its kick, and, when Hangs, a send can   *)
(* never end. A hung send never blocks a sender, but its drainer holds the *)
(* lock, so no later message is delivered until the drainer is killed:     *)
(* Die from "hung", after which the next sweep starts a drainer. Failing   *)
(* or dying releases the lock, as closing the descriptor does.             *)
(*                                                                         *)
(* The sweep (dashboard_lanes.py sweep-deferred running tell.py Main with  *)
(* no message) starts a drainer when messages wait and the lock is free.   *)
(* The model grants one sweep per failed send or death and no more         *)
(* (owed), so a message that a drainer which ended well left behind must   *)
(* be delivered by the relist, not by a sweep.                             *)
(*                                                                         *)
(* A message is <<sender, index>>; each of Senders queues 1..N in order.   *)
(* Failures bounds the sends that fail, the drainers that die and the      *)
(* drainers that do not start.                                             *)
(*                                                                         *)
(* Bugs: "waitOnWake", a sender that waits until no drainer holds the      *)
(* lock (the synchronous wake before Main 657); "noRelist", a drainer that *)
(* exits after its release without listing again; "dropOnFail", a drainer  *)
(* that deletes the batch whose send failed; "noRetry", no sweep.          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS Senders, N, Failures, Hangs, Bug
VARIABLES count, spc, inbox, delivered, dpc, lock, batch, fails, owed
vars == <<count, spc, inbox, delivered, dpc, lock, batch, fails, owed>>
ASSUME /\ IsFiniteSet(Senders) /\ N \in Nat /\ Failures \in Nat
       /\ Hangs \in BOOLEAN
       /\ Bug \in {"none", "waitOnWake", "noRelist", "dropOnFail", "noRetry"}

Range(s) == {s[i] : i \in 1..Len(s)}
Msgs == Senders \X (1..N)
Without(s, b) == SelectSeq(s, LAMBDA m : m \notin Range(b))
Sent == UNION {{<<s, k>> : k \in 1..count[s]} : s \in Senders}
(* The drainer's steps while it holds the lock.                           *)
Holding == {"list", "sending", "sent", "hung", "release"}

TypeOK == /\ count \in [Senders -> 0..N]
          /\ spc \in [Senders -> {"idle", "kick", "wait"}]
          /\ inbox \in Seq(Msgs) /\ delivered \in Seq(Msgs)
          /\ dpc \in Holding \cup {"off", "relist"}
          /\ lock \in BOOLEAN /\ batch \in Seq(Msgs)
          /\ fails \in 0..Failures /\ owed \in 0..Failures

Init == /\ count = [s \in Senders |-> 0] /\ spc = [s \in Senders |-> "idle"]
        /\ inbox = <<>> /\ delivered = <<>> /\ dpc = "off" /\ lock = FALSE
        /\ batch = <<>> /\ fails = 0 /\ owed = 0

(* A sender links its next message into the inbox (inbox.link).           *)
Queue(s) ==
    /\ spc[s] = "idle" /\ count[s] < N
    /\ count' = [count EXCEPT ![s] = @ + 1]
    /\ inbox' = Append(inbox, <<s, count[s] + 1>>)
    /\ spc' = [spc EXCEPT ![s] = "kick"]
    /\ UNCHANGED <<delivered, dpc, lock, batch, fails, owed>>

(* The sender tries the lock without blocking: free, it starts a drainer  *)
(* that holds it (a drainer that was about to relist then finds it held   *)
(* and exits, so the new one stands for both); held, the holder drains.   *)
(* Then it returns, or, with waitOnWake, waits.                           *)
Kick(s) ==
    /\ spc[s] = "kick"
    /\ IF ~lock THEN lock' = TRUE /\ dpc' = "list"
                ELSE UNCHANGED <<lock, dpc>>
    /\ spc' = [spc EXCEPT ![s] = IF Bug = "waitOnWake" THEN "wait"
                                                      ELSE "idle"]
    /\ UNCHANGED <<count, inbox, delivered, batch, fails, owed>>

(* waitOnWake: the sender returns once no drainer holds the lock.         *)
Return(s) ==
    /\ spc[s] = "wait" /\ ~lock
    /\ spc' = [spc EXCEPT ![s] = "idle"]
    /\ UNCHANGED <<count, inbox, delivered, dpc, lock, batch, fails, owed>>

(* The sweep: a drainer for messages that wait, once per failure.         *)
Sweep ==
    /\ Bug # "noRetry" /\ owed > 0 /\ inbox # <<>> /\ ~lock
    /\ lock' = TRUE /\ dpc' = "list" /\ owed' = owed - 1
    /\ UNCHANGED <<count, spc, inbox, delivered, batch, fails>>

(* The drainer lists the inbox: a batch to send, or nothing.              *)
List ==
    /\ dpc = "list"
    /\ IF inbox = <<>> THEN dpc' = "release" /\ UNCHANGED batch
                       ELSE dpc' = "sending" /\ batch' = inbox
    /\ UNCHANGED <<count, spc, inbox, delivered, lock, fails, owed>>

(* The send reaches Main: the batch is delivered, in order.               *)
Deliver ==
    /\ dpc = "sending"
    /\ delivered' = delivered \o batch /\ dpc' = "sent"
    /\ UNCHANGED <<count, spc, inbox, lock, batch, fails, owed>>

(* The send fails: the drainer exits and the files stay (dropOnFail       *)
(* deletes them).                                                         *)
Fail ==
    /\ dpc = "sending" /\ fails < Failures
    /\ fails' = fails + 1 /\ owed' = owed + 1
    /\ dpc' = "off" /\ lock' = FALSE
    /\ inbox' = IF Bug = "dropOnFail" THEN Without(inbox, batch) ELSE inbox
    /\ UNCHANGED <<count, spc, delivered, batch>>

(* The send never ends: the drainer holds the lock until it is killed     *)
(* (Die).                                                                 *)
Hang ==
    /\ Hangs /\ dpc = "sending" /\ dpc' = "hung"
    /\ UNCHANGED <<count, spc, inbox, delivered, lock, batch, fails, owed>>

(* The drainer deletes what it sent and lists again.                      *)
Clear ==
    /\ dpc = "sent"
    /\ inbox' = Without(inbox, batch) /\ dpc' = "list"
    /\ UNCHANGED <<count, spc, delivered, lock, batch, fails, owed>>

(* The drainer dies at a step: before or after its send, before its       *)
(* release or its relist, or is killed while its send hangs (the cancel   *)
(* path: the flock goes with the drainer's descriptor, and the sweep      *)
(* starts the next). The files stay (a batch it sent is sent again).      *)
Die ==
    /\ dpc \in {"list", "sending", "sent", "hung", "release", "relist"}
    /\ fails < Failures
    /\ fails' = fails + 1 /\ owed' = owed + 1
    /\ dpc' = "off" /\ lock' = FALSE
    /\ UNCHANGED <<count, spc, inbox, delivered, batch>>

(* The sender's drainer cannot start (main_inbox.send says so on stderr), *)
(* or the sender dies between its link and its kick: the message waits.   *)
NoStart(s) ==
    /\ spc[s] = "kick" /\ fails < Failures
    /\ spc' = [spc EXCEPT ![s] = "idle"]
    /\ fails' = fails + 1 /\ owed' = owed + 1
    /\ UNCHANGED <<count, inbox, delivered, dpc, lock, batch>>

(* After an empty listing the drainer releases the lock.                  *)
Release ==
    /\ dpc = "release"
    /\ lock' = FALSE
    /\ dpc' = IF Bug = "noRelist" THEN "off" ELSE "relist"
    /\ UNCHANGED <<count, spc, inbox, delivered, batch, fails, owed>>

(* It lists once more: a message queued since, whose sender found the     *)
(* lock held, makes it take the lock again; else it exits.                *)
Relist ==
    /\ dpc = "relist"
    /\ IF inbox # <<>> THEN lock' = TRUE /\ dpc' = "list"
                       ELSE dpc' = "off" /\ UNCHANGED lock
    /\ UNCHANGED <<count, spc, inbox, delivered, batch, fails, owed>>

Next == \/ \E s \in Senders : Queue(s) \/ Kick(s) \/ Return(s) \/ NoStart(s)
        \/ Sweep \/ List \/ Deliver \/ Fail \/ Hang \/ Clear \/ Die
        \/ Release \/ Relist

Spec == Init /\ [][Next]_vars
        /\ \A s \in Senders : WF_vars(Kick(s)) /\ WF_vars(Return(s))
        /\ WF_vars(Sweep) /\ WF_vars(List) /\ WF_vars(Deliver)
        /\ WF_vars(Clear) /\ WF_vars(Release) /\ WF_vars(Relist)

(* One drainer: the lock is held exactly while a drainer runs under it.   *)
OneDrainer == lock <=> dpc \in Holding

(* Every message queued is in the inbox or delivered.                     *)
NoLoss == Sent \subseteq (Range(inbox) \cup Range(delivered))

(* A sender's messages first reach Main in the order queued: each message *)
(* is the sender's first, a repeat, or the one after a message already    *)
(* delivered. A resend repeats a batch; it never skips ahead.             *)
PerSenderFifo ==
    \A i \in 1..Len(delivered) :
        LET s == delivered[i][1] k == delivered[i][2]
            before == {delivered[j][2] : j \in {x \in 1..(i - 1) :
                                                delivered[x][1] = s}}
        IN k = 1 \/ k \in before \/ (k - 1) \in before

(* Every message is delivered (checked with sends that end).              *)
Delivered == \A m \in Msgs : (m \in Sent) ~> (m \in Range(delivered))

(* A sender's call returns, whatever the drainer does.                    *)
SendReturns == \A s \in Senders : (spc[s] # "idle") ~> (spc[s] = "idle")
===============================================================================
