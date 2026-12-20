\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE atime_open_keeps_attrs -----------------------
(***************************************************************************)
(* Not the code: a cold read-only open does not make the file's attributes *)
(* unknown, nor write its held_inodes row (DirCacheFS::OpenInode without   *)
(* its transaction).                                                       *)
(*                                                                         *)
(* Put in by OpenMark <- OpenMarkKeepsAttrs. Expected: FileExact is        *)
(* violated: F's attributes recorded (valid, not dirty), F opened, a read  *)
(* moves its access time, the daemon dies before the release: the restart *)
(* serves the access time from before the read. Also ClearOnlyAfterSync's  *)
(* premise test (premise_clear_only_after_sync_file.cfg): a sync point     *)
(* clears the row of an open F whose attributes are current.               *)
(***************************************************************************)
EXTENDS MC

OpenMarkKeepsAttrs ==
    /\ UNCHANGED <<dbCur, dbOpts>>
    /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
=============================================================================
