\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_moved_in_point -----------------------
(***************************************************************************)
(* Not the plan: a directory that has been fsynced in a point is taken to  *)
(* have made every name in it durable, one that came into it later too.    *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a point fsyncs D and E, F     *)
(* moves from D to E, and F's fsync clears its row with E's new name in    *)
(* memory alone. (Put in by ChangeEndsCover <- Off.)                       *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
