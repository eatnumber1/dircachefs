\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE durability_failure_not_recorded ------------------
(***************************************************************************)
(* Not the code: a start on the same boot takes the cache whose disk       *)
(* failed, as it takes one after a kill of the daemon. The kernel still    *)
(* shows every commit, so nothing looks wrong, but the frames that the     *)
(* disk refused never get there, and SQLite's recovery after a power loss  *)
(* stops at them. Every later durable point of the new run says OK and     *)
(* makes nothing durable. dcfs records the failure in /run/dcfs            *)
(* (dcfs/cache_failure.h), and a start that finds the record refuses.      *)
(*                                                                         *)
(* Re-introduced by BugFailureNotRecorded. Expected: BoundAtRequestEnd is  *)
(* violated: a fill, a failure, the start, and a request whose sync point  *)
(* ends with the fill still losable.                                       *)
(***************************************************************************)
EXTENDS durability
=============================================================================
