\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_unseen_no_bit -----------------------
(***************************************************************************)
(* Row F3025: a row of F made while a mapping or a dead mount may still    *)
(* store to it has no written bit, so that a point takes ext4's root fsync *)
(* alone to cover it.                                                      *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened and closed with a *)
(* mapping left, a point clears its row, a chmod marks it again with no    *)
(* bit, a store grows F, the last FORGET comes, and the root's fsync and a *)
(* change's proof clear the row with the size in memory alone. (Put in by  *)
(* UnseenMark <- NoUnseenMark. writeback_unseen_no_bit_btrfs.cfg: btrfs's  *)
(* commit.)                                                                *)
(***************************************************************************)
EXTENDS writeback

NoUnseenMark == FALSE
=============================================================================
