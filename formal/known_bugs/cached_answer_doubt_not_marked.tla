\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cached_answer_doubt_not_marked -------------------
(***************************************************************************)
(* A doubt enters the set with no mark at all.                             *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: a request reads the rows, a plain change of one file begins,  *)
(* and a doubt of the other enters the set. The check finds nothing marked *)
(* or moved, and the answer has the old row of the one and the doubt of    *)
(* the other, which were never together.                                   *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
