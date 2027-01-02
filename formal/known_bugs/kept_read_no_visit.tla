\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE kept_read_no_visit -------------------------
(***************************************************************************)
(* The writer copies the log without a visit to the readers.               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: LogBounded is violated: a   *)
(* reader's transaction stays on the log after the copy, perhaps for ever; *)
(* the next write cannot start the log over and makes it longer.           *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
