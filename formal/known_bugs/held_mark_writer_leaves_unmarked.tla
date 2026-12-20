\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE held_mark_writer_leaves_unmarked ----------------
(***************************************************************************)
(* Not the code: the last writer's release while a read-only open keeps F *)
(* held writes no held_inodes row (WriterLeavesMark).                      *)
(*                                                                         *)
(* Put in by WriterLeavesMark <- WriterLeavesNoMark. Expected: CrashSafe   *)
(* is violated: F opened for writing (its row a mutation's), opened for    *)
(* reading (warm: no row), the writer released, a sync point clears the    *)
(* row, a read stamps the access time in memory, the daemon dies; the     *)
(* start has no held row, so no late close, and a refresh records the      *)
(* unwritten access time clean (cache ahead after a power loss).          *)
(***************************************************************************)
EXTENDS MC

WriterLeavesNoMark(leaves) == UnchangedDB
=============================================================================
