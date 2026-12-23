\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE stop_trusts_abort --------------------------
(***************************************************************************)
(* Not the code: the stop takes the end of the connection, which an abort  *)
(* through fusectl or `umount -f` of a busy mount gives too, for the end   *)
(* of the mount's superblock, and ends every hold (row F3038).             *)
(*                                                                         *)
(* Put in by StopSeesGone <- AbortIsTheEnd. Expected: CacheNeverWrong is   *)
(* violated: F opened for writing, the connection aborted, a stop that     *)
(* records F's attributes current and is clean, a write through the dead   *)
(* mount's open file, its close, and a start that finds no dead            *)
(* connection, trusts the row and serves the attributes from before the    *)
(* write.                                                                  *)
(***************************************************************************)
EXTENDS MC

AbortIsTheEnd(gone) == {TRUE}
=============================================================================
