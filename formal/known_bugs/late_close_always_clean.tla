\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE late_close_always_clean ----------------------
(***************************************************************************)
(* Not the code: the start's late close after a daemon crash records clean *)
(* whatever it read (LateCloseCode without CloseClean).                    *)
(*                                                                         *)
(* Put in by LateClose <- LateCloseAlwaysClean. Expected: CrashSafe is     *)
(* violated: F opened, a read stamps its access time in memory, the        *)
(* daemon dies, its holder closes, the start records the unwritten access  *)
(* time clean, and a power loss may take the backing back.                 *)
(***************************************************************************)
EXTENDS MC

LateCloseAlwaysClean(d) ==
    IF ~dbCur.fRow \/ ~dbCur.fHeldMark THEN d
    ELSE IF dbCur.fDirty = "mut" \/ ~bCur.fn THEN EndHeld(d)
    ELSE CloseRow(d, bCur.f, TRUE, TRUE)
=============================================================================
