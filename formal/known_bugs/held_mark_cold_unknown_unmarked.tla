\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE held_mark_cold_unknown_unmarked -----------------
(***************************************************************************)
(* Not the code: a cold read-only open of a row whose attributes are       *)
(* unknown already commits nothing (no held_inodes row).                   *)
(*                                                                         *)
(* Put in by OpenMark <- OpenMarkSkipsUnknown. Expected: CrashSafe is      *)
(* violated: F's row unknown, F opened, a read stamps its access time in   *)
(* memory, the daemon dies; the start has no held row, so no late close,   *)
(* and a refresh records the unwritten access time clean (cache ahead      *)
(* after a power loss). So the cold open's row is needed whatever the      *)
(* attributes were.                                                        *)
(***************************************************************************)
EXTENDS MC

OpenMarkSkipsUnknown ==
    IF dbCur.fValid THEN OpenMarkCode
    ELSE UnchangedDB /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
=============================================================================
