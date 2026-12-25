\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gone_rows_closed_unsynced ---------------------
(***************************************************************************)
(* Not the code: a covered directory is closed with no sync of the backing.*)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated: f*)
(* is moved out of B; an orderly stop; the start with the option closes B; *)
(* f's removal begins, and a power loss undoes the move: the backing cannot*)
(* read f, B is not asked, and f's row goes, though B names it.            *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
