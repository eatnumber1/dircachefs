\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_clock_not_moved ----------------
(***************************************************************************)
(* The writer ends the mark and does not move the clock.                   *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the request reads a held row, the hold goes, and the check    *)
(* finds the same clock.                                                   *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
