\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE writeback_written_between ----------------------
(***************************************************************************)
(* The code until row F3233: on ext4 a point clears the row of a file that *)
(* was written between the file's own call and the commit. It asked for no *)
(* change since the commit began, and requests are served between the two. *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's data is written out, F is *)
(* opened, written and closed, the root's fsync commits without the new    *)
(* data's blocks and size, and a later change is taken as the proof. (Put  *)
(* in by ChangeEndsOwnCall <- Off.)                                        *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
