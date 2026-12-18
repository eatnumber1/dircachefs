\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE durability_poisoned_run_goes_on -----------------
(***************************************************************************)
(* The code before step 25.28d (row F1581's): the connection held a failed *)
(* fsync of the WAL and every later durable point returned it, but the run *)
(* went on serving. Every commit since the last durable point that         *)
(* succeeded stayed losable until the next start, so a request that began *)
(* with an interval-old commit ended with it still losable.                *)
(*                                                                         *)
(* Re-introduced by BugPoisonedRunGoesOn. Expected: BoundAtRequestEnd is   *)
(* violated: a fill, three ticks, a request whose sync point's durable    *)
(* point fails, and which ends with the fill still losable.                *)
(***************************************************************************)
EXTENDS durability
=============================================================================
