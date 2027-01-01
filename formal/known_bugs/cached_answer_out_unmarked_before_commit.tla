\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------- MODULE cached_answer_out_unmarked_before_commit --------------
(***************************************************************************)
(* An "out" leaves the set as a doubt enters it: inside the transaction,   *)
(* with a mark that ends before the commit.                                *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: a request that begins after the mark's end finds the file in  *)
(* no set, and reads the old row, which is still known.                    *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
