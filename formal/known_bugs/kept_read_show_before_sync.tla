\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_read_show_before_sync ---------------------
(***************************************************************************)
(* A commit with synchronous=FULL can be seen before its log is synced.    *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: SyncedBeforeShown is        *)
(* violated: the commit is visible and its frames are not on the disk.     *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
