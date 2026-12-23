\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE writeback_old_proof -------------------------
(***************************************************************************)
(* Not the plan: on ext4 a change that began before the root's fsync       *)
(* returned is taken as the proof.                                         *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: its handle starts, a          *)
(* directory's commit then fails, the fsync returns 0, and the change      *)
(* replies. (Put in by IsProof <- AnyProof, with Overlap.)                 *)
(***************************************************************************)
EXTENDS writeback

AnyProof(f) == TRUE
=============================================================================
