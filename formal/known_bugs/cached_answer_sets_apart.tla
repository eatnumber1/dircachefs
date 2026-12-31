\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE cached_answer_sets_apart ---------------------
(***************************************************************************)
(* The request asks whether a file is marked or has moved, and looks at    *)
(* the sets in a later step.                                               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the check passes, a hold goes, and the look at the sets       *)
(* counts the old row as known.                                            *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
