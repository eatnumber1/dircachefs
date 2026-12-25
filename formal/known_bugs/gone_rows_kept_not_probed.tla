\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gone_rows_kept_not_probed ---------------------
(***************************************************************************)
(* Not the code: a row that an earlier start kept is taken for one whose   *)
(* handle says ESTALE.                                                     *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptRowsEnd is violated: an *)
(* unlink of f fails; crash; the backing cannot read f, a listing fails,   *)
(* and f's row is kept; from then on it can be read, and no start notices: *)
(* the row is kept for as long as one directory cannot be listed.          *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
