\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE gone_rows_unrecorded_goes_on -------------------
(***************************************************************************)
(* Not the code: a start that could not record which rows it kept goes on. *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated: f*)
(* is moved out of g; its unlink begins and fails; g is removed; a power   *)
(* loss gives g back, with f in it; B's listing fails, and the database    *)
(* refuses to record that f's row is kept; the run finds g, which has no   *)
(* row, and does not note that a name in it may be lost; the next start    *)
(* does not ask it, the backing cannot read f, and f's row goes.           *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
