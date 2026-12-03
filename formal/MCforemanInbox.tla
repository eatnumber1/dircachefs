\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
(* The view of the liveness checks (F1146): one TLC node for each value of *)
(* it. It drops `prior`, `returned`, `named` and the order, the tag bit    *)
(* of each `got` entry and its repeats, and keeps ReadMsgs. Why it is      *)
(* sound, and the rule for a new variable, are only in                     *)
(* formal/README-foreman-inbox.md.                                         *)
(***************************************************************************)
LiveView == <<inbox, mark, ReadMsgs, counter, seqHold, spc, sidx, spick,
              dpc, batch, tags, ai, live, closed, timer, orphans, stray,
              rechecks, retries, deferred, woken, defers, sendHold,
              wakeHold, drainHold, crashes, published>>
=============================================================================
