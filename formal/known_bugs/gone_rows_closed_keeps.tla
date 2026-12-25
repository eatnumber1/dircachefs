\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gone_rows_closed_keeps ----------------------
(***************************************************************************)
(* Not the code: the rows keep their marks when a covered directory is     *)
(* closed.                                                                 *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* an unlink of f in B fails, and its name stays unknown; the start with   *)
(* the option forgets it with all that is below B; another mutation of f;  *)
(* crash; the backing cannot read f, no name asked holds it, and its row   *)
(* goes, though B names it.                                                *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
