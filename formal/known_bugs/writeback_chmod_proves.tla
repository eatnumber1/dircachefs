\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_chmod_proves ------------------------
(***************************************************************************)
(* Not the plan: a chmod that succeeds is taken as the proof that ext4's   *)
(* journal had not aborted. ext4 ignores a refused handle there            *)
(* (ext4_dirty_inode) and returns 0 the first time.                        *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, its      *)
(* commit fails, the root's fsync returns 0, and a chmod of F returns 0.   *)
(* (Put in by TakenAsProof <- AnyChange.)                                  *)
(***************************************************************************)
EXTENDS writeback

AnyChange == Proofs \cup {"chmod"}
=============================================================================
