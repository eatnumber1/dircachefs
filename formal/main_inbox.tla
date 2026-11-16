\* SPDX-License-Identifier: MIT
------------------------------ MODULE main_inbox ------------------------------
(***************************************************************************)
(* F972 (Main 516, 531): the message path to Main's session, as           *)
(* tools/agents/wake_orchestrator.py's switch route will keep it           *)
(* (docs/plan/notes/f972-main-inbox.md, "Model").                          *)
(*                                                                         *)
(* Main's session runs its own turns and SendMessage queues into it, so    *)
(* unlike formal/foreman_inbox.tla there is no drainer and no session      *)
(* lock. What is modelled is the pending file and its lock. A sender       *)
(* takes the lock (flock), appends its message to the pending file and     *)
(* starts a wake, which still holds the lock: it sends the whole file as   *)
(* one batch, in order, then clears the batch from the file and releases    *)
(* the lock. The send can fail (the file keeps the batch) and the wake can *)
(* die after its send and before its clear (the file keeps the batch and   *)
(* the next wake sends it again: delivery is at least once). Dying         *)
(* releases the lock, as closing the descriptor does.                      *)
(*                                                                         *)
(* A kept batch needs a retry trigger, the constant Retry (the ruling      *)
(* F972's note asks Main for): "sweep" retries a non-empty file on its own *)
(* (the deferred sweep); "next" only when a new message arrives.           *)
(*                                                                         *)
(* A message is <<sender, index>>; each of Senders sends 1..N in order.     *)
(* Failures bounds the sends that fail and the wakes that die, so a        *)
(* retry that is fair can finish.                                          *)
(*                                                                         *)
(* Bug "dropOnFail" is the switch route today (it keeps nothing); bug      *)
(* "noRetry" never sends a kept message again: a message that arrives      *)
(* while the file is non-empty is appended and not sent, and no sweep      *)
(* runs.                                                                   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS Senders, N, Failures, Retry, Bug
VARIABLES count, pending, delivered, phase, batch, fails
vars == <<count, pending, delivered, phase, batch, fails>>
ASSUME /\ IsFiniteSet(Senders) /\ N \in Nat /\ Failures \in Nat
       /\ Retry \in {"sweep", "next"}
       /\ Bug \in {"none", "dropOnFail", "noRetry"}

Range(s) == {s[i] : i \in 1..Len(s)}
Msgs == Senders \X (1..N)
Without(s, b) == SelectSeq(s, LAMBDA m : m \notin Range(b))
Sent == UNION {{<<s, k>> : k \in 1..count[s]} : s \in Senders}

TypeOK == /\ count \in [Senders -> 0..N]
          /\ pending \in Seq(Msgs) /\ delivered \in Seq(Msgs)
          /\ phase \in {"idle", "sending", "sent"}
          /\ batch \in Seq(Msgs) /\ fails \in 0..Failures

Init == /\ count = [s \in Senders |-> 0] /\ pending = <<>>
        /\ delivered = <<>> /\ phase = "idle" /\ batch = <<>>
        /\ fails = 0

(* A sender: with the lock free, appends its next message and, unless the *)
(* file is stuck (noRetry), starts the wake that sends the file.          *)
Send(s) ==
    /\ phase = "idle" /\ count[s] < N
    /\ LET m == <<s, count[s] + 1>>
           file == Append(pending, m)
       IN /\ count' = [count EXCEPT ![s] = @ + 1]
          /\ pending' = file
          /\ IF Bug = "noRetry" /\ pending # <<>>
                THEN UNCHANGED <<phase, batch>>
                ELSE /\ phase' = "sending" /\ batch' = file
    /\ UNCHANGED <<delivered, fails>>

(* The retry by sweep: a non-empty file is sent on its own.               *)
Sweep ==
    /\ Retry = "sweep" /\ Bug # "noRetry"
    /\ phase = "idle" /\ pending # <<>>
    /\ phase' = "sending" /\ batch' = pending
    /\ UNCHANGED <<count, pending, delivered, fails>>

(* The send reaches Main: the batch is delivered, in order.               *)
Deliver ==
    /\ phase = "sending"
    /\ delivered' = delivered \o batch /\ phase' = "sent"
    /\ UNCHANGED <<count, pending, batch, fails>>

(* The send fails: the file keeps the batch (dropOnFail drops it).        *)
Fail ==
    /\ phase = "sending" /\ fails < Failures
    /\ fails' = fails + 1 /\ phase' = "idle"
    /\ pending' = IF Bug = "dropOnFail" THEN Without(pending, batch)
                  ELSE pending
    /\ UNCHANGED <<count, delivered, batch>>

(* The wake clears what it sent and releases the lock.                    *)
Clear ==
    /\ phase = "sent"
    /\ pending' = Without(pending, batch) /\ phase' = "idle"
    /\ UNCHANGED <<count, delivered, batch, fails>>

(* The wake dies between its send and its clear: the batch stays.         *)
Die ==
    /\ phase = "sent" /\ fails < Failures
    /\ fails' = fails + 1 /\ phase' = "idle"
    /\ UNCHANGED <<count, pending, delivered, batch>>

Next == \/ \E s \in Senders : Send(s)
        \/ Sweep \/ Deliver \/ Fail \/ Clear \/ Die

Spec == Init /\ [][Next]_vars
        /\ \A s \in Senders : WF_vars(Send(s))
        /\ WF_vars(Sweep) /\ WF_vars(Deliver) /\ WF_vars(Clear)

(* Every message sent is in the file or delivered.                        *)
NoLoss == Sent \subseteq (Range(pending) \cup Range(delivered))

(* A sender's messages first reach Main in the order sent: each message   *)
(* is the sender's first, a repeat, or the one after a message already    *)
(* delivered. A resend repeats a batch; it never skips ahead.             *)
PerSenderFifo ==
    \A i \in 1..Len(delivered) :
        LET s == delivered[i][1] k == delivered[i][2]
            before == {delivered[j][2] : j \in {x \in 1..(i - 1) :
                                                delivered[x][1] = s}}
        IN k = 1 \/ k \in before \/ (k - 1) \in before

(* Every message is delivered.                                            *)
Delivered == \A m \in Msgs : (m \in Sent) ~> (m \in Range(delivered))
===============================================================================
