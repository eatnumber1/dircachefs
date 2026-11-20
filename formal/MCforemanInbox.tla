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
(* The view of the liveness checks (F1146). TLC has one graph node for    *)
(* each value of the VIEW (Specifying Systems, 14.3.3). LiveView drops    *)
(* `prior`, `returned` and `named`, ghosts, and the order, tags and       *)
(* repeats of `got`: it keeps ReadMsgs. They are read only to update      *)
(* dropped variables, by TypeOK and by the order and duplicate            *)
(* invariants, and by no guard; every step that changes one changes a     *)
(* kept variable (spc or dpc). So the view is a congruence for Next and   *)
(* FairSpec, and the two properties name only kept variables. The         *)
(* argument, the rule for a new variable and the checks are in            *)
(* formal/README-foreman-inbox.md.                                        *)
(***************************************************************************)
LiveView == <<inbox, mark, ReadMsgs, counter, seqHold, spc, sidx, spick,
              dpc, batch, tags, ai, live, closed, timer, orphans, stray,
              rechecks, retries, deferred, woken, defers, sendHold,
              wakeHold, drainHold, crashes, published>>
=============================================================================
