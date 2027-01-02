\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_read_visit_skips_busy ---------------------
(***************************************************************************)
(* The writer does not wait for an answer in progress.                     *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: LogBounded is violated: an  *)
(* answer reads from the log all through the copy, so the next write       *)
(* cannot start the log over. With readers that never pause there is such  *)
(* an answer at each copy, and the log has no end.                         *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
