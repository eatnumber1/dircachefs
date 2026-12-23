\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE crash_rows_carried -------------------------
(***************************************************************************)
(* Not the code: a start after a crash of the daemon alone carries every  *)
(* dirty row, those of the crashed run (or of one that crashed before it) *)
(* included, as if the stop had been orderly.                             *)
(*                                                                         *)
(* Put in by CarriedAcross <- EveryRowCarried. Expected: CacheNeverWrong  *)
(* (CapOK) is violated: F is opened for writing and a getxattr records    *)
(* its security.capability; the daemon dies; a write through the dead     *)
(* mount removes the capability on the backing alone, and the writer      *)
(* closes; the start carries F's row and serves the capability.           *)
(***************************************************************************)
EXTENDS MC

EveryRowCarried(d) == IF CrashCarries THEN DirtyObjects(d) ELSE {}
=============================================================================
