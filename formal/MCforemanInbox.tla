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
=============================================================================
