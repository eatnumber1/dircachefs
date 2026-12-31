\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE cached_answer_no_check ----------------------
(***************************************************************************)
(* The request looks at the sets and replies, and never asks whether a     *)
(* file is marked or has moved.                                            *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the writer commits a new row, the request reads it and, with  *)
(* no check, gives the new row as known while memory has not followed.     *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
