\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_read_no_visit_after_copy --------------------
(***************************************************************************)
(* The writer does not visit the readers after the copy.                   *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: LogBounded is violated: an  *)
(* answer that began before the end of the copy still reads from the log   *)
(* as the next write begins, which cannot start it over.                   *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
