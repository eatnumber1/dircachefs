\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_fail_after_unmark ----------------
(***************************************************************************)
(* A failed commit ends the mark, and only then puts the file in           *)
(* unmarked_holds.                                                         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the mark is gone while memory has not followed, a request     *)
(* takes a Version, reads the still-known row, and answers in that gap.    *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
