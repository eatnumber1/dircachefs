\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_lazytime_read -----------------------
(***************************************************************************)
(* Not the plan: on an ext4 lazytime mount a file whose access time alone  *)
(* has changed gets no fsync of its own, the root's covering its row.      *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is read, which moves its    *)
(* access time in memory alone; the root's fsync commits nothing of it,    *)
(* and a change's proof clears the row. (Put in by NeedsOwnStep <-         *)
(* WrittenAlone.)                                                          *)
(***************************************************************************)
EXTENDS writeback

WrittenAlone == Written(db)
=============================================================================
