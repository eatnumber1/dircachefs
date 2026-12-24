\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE gone_rows_count_for_sole ---------------------
(***************************************************************************)
(* Not the code: rule 2 goes by a recorded count of 1, whether or not the  *)
(* link was at a name the cache knew.                                      *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* f's row is there, and no name of it (a listing that a mutation          *)
(* overlapped); a mutation by its nodeid; crash; the backing cannot read f;*)
(* no name asked holds it, and its row goes, though a name does.           *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
