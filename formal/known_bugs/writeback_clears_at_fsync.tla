\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_clears_at_fsync ----------------------
(***************************************************************************)
(* Not the plan: on ext4 the rows go as soon as the root's fsync has       *)
(* returned 0.                                                             *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, the      *)
(* journal's own commit of it fails with nothing running, and the fsync    *)
(* finds no transaction and returns 0. (Put in by NeedsProof <-            *)
(* NoProofNeeded.)                                                         *)
(***************************************************************************)
EXTENDS writeback

NoProofNeeded == FALSE
=============================================================================
