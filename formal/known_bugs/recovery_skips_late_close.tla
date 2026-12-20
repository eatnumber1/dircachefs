\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE recovery_skips_late_close ---------------------
(***************************************************************************)
(* Not the code: the start after a crash ends a read-only hold the crashed *)
(* run never released without recording anything (its held_inodes row     *)
(* goes, F's attributes stay unknown and its row clean), as the first      *)
(* version of "unknown on read" did.                                       *)
(*                                                                         *)
(* Put in by LateClose <- LateCloseSkipped. Expected: CrashSafe is         *)
(* violated: F opened (unknown), a read stamps its access time in the      *)
(* backing filesystem's memory, the daemon dies, the start leaves F        *)
(* unknown and clean, a getattr's refresh records the unwritten access     *)
(* time clean; a power loss now may take the backing back to before the    *)
(* read while the cache keeps it (cache ahead).                            *)
(***************************************************************************)
EXTENDS MC

LateCloseSkipped(d) == IF dbCur.fHeldMark THEN EndHeld(d) ELSE d
=============================================================================
