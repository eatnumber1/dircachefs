\* SPDX-License-Identifier: MIT
--------------------------- MODULE MCforemanInbox ---------------------------
EXTENDS foreman_inbox
(***************************************************************************)
(* Finite scopes, not deployment limits: sender "a" sends two messages, so *)
(* PerSenderFifo has a pair to order, and "b" one, which can land before,  *)
(* between or after them. One slot: only a drainer that holds the lock has *)
(* one, so a send that got the lock always finds it free (SendNeverBlocks  *)
(* would fail if it did not).                                              *)
(***************************************************************************)
TwoSenders == [s \in {"a", "b"} |-> IF s = "a" THEN 2 ELSE 1]

(***************************************************************************)
(* The view of the liveness checks (F1146). TLC makes a node of its graph  *)
(* of the value of the VIEW, not of all variables (Specifying Systems,     *)
(* 14.3.3). LiveView drops `prior`, `returned` and `named`, ghosts, and    *)
(* of `got` the order, the tags and the repeats: it keeps ReadMsgs, the    *)
(* set of the messages read. Those are read only to update themselves      *)
(* (Begin: returned into prior; Link: named; Read and Echo: got), by       *)
(* TypeOK and by the order invariants. No guard reads one, in any Bug      *)
(* variant, and no update of a variable the view keeps does. Every step    *)
(* that changes one changes a kept variable too (spc or dpc), so no fair   *)
(* step becomes a stutter. So two states with one view have the same       *)
(* enabled steps and steps to states with one view: the view is a          *)
(* congruence for Next and FairSpec. EveryMessageRead (published,          *)
(* ReadMsgs) and DeferredIsWoken (deferred) name only kept variables.      *)
(* That is why the merging cannot hide or invent a cycle here, as a view   *)
(* that merges states with different futures can. A variable may stay out  *)
(* of the view only on those terms, and the invariants that read it are    *)
(* not checked under the view: TLC checks an invariant on one state of     *)
(* each class. The configurations that name the view check no invariant,   *)
(* and the configurations with the invariants have no view.                *)
(***************************************************************************)
LiveView == <<inbox, mark, ReadMsgs, counter, seqHold, spc, sidx, spick,
              dpc, batch, tags, ai, live, closed, timer, orphans, stray,
              rechecks, retries, deferred, woken, defers, sendHold,
              wakeHold, drainHold, crashes, published>>
=============================================================================
