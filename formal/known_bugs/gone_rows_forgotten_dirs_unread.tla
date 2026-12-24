\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE gone_rows_forgotten_dirs_unread ------------------
(***************************************************************************)
(* Not the code: the start asks only the names marked unknown, not the     *)
(* directories whose listing a recovery forgot.                            *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* an unlink of f fails; crash; the start forgets A's listing, and its re- *)
(* read fails; the backing cannot read f, no name is unknown, and f's row  *)
(* goes, though A names it.                                                *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
