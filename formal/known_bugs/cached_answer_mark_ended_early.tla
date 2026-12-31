\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_mark_ended_early ----------------
(***************************************************************************)
(* The writer ends the mark and moves the clock, and only then changes     *)
(* memory.                                                                 *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the mark is gone, a request takes a Version, reads the new    *)
(* rows and the old sets, and the check finds nothing marked or moved.     *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
