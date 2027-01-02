\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE writeback_open_proves ------------------------
(***************************************************************************)
(* Not the plan: an open that succeeds is taken as the proof that ext4's   *)
(* journal had not aborted. It starts no handle. Until F4237 the code took *)
(* one so: a create whose name is there already opens what has the name.   *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, its      *)
(* commit fails, the root's fsync returns 0, and an open of F returns 0.   *)
(* (Put in by TakenAsProof <- AnyOpen.)                                    *)
(***************************************************************************)
EXTENDS writeback

AnyOpen == Proofs \cup {"open"}
=============================================================================
