\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_remount_trusted ----------------------
(***************************************************************************)
(* Not the plan: a start over another mount of SOURCE than the last run's, *)
(* in the same boot, takes what the filesystem shows for what the disk     *)
(* has. Another mount of the device may have kept the superblock, its page *)
(* cache and the errors it has told.                                       *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's data is not written, its  *)
(* fsync says so and the row is marked, dcfs stops, SOURCE is mounted      *)
(* again, the start takes the mark away, and the next fsync returns 0.     *)
(* (Put in by RemountedNeed <- MarkTaken.)                                 *)
(***************************************************************************)
EXTENDS writeback

MarkTaken(need) == IF need = "created" THEN need ELSE "changed"
=============================================================================
