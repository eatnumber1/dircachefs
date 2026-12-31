\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_version_after_read ----------------
(***************************************************************************)
(* The request reads the rows, and only then takes its Version.            *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: AnswerIsAMoment is          *)
(* violated: the request reads the rows before it takes the Version of     *)
(* its start, a whole write falls between, and the check finds nothing     *)
(* moved. This is the old Version the orchestrator named.                  *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
