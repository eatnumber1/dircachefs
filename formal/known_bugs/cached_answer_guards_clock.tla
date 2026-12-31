\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE cached_answer_guards_clock --------------------
(***************************************************************************)
(* A plain change marks its file with the guards' own clock, in the       *)
(* step before its record, so the record refuses by its own rule.         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ChangeRecords is violated:  *)
(* the plain change writes the disk, marks the file and moves the         *)
(* guards' clock, then the record finds the file moved and refuses.       *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
