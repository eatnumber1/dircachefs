\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_mark_after_commit ----------------
(***************************************************************************)
(* The writer commits, and only then marks its files.                      *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the commit is visible, a request reads the new rows and the   *)
(* old sets, and nothing is marked yet.                                    *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
