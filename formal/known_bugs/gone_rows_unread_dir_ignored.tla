\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE gone_rows_unread_dir_ignored -------------------
(***************************************************************************)
(* Not the code: rule 2 decides past a directory that says ESTALE and is   *)
(* not known to be gone.                                                   *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* an unlink of f in g fails; crash; the backing can read neither: g has   *)
(* its name in B, f is found nowhere, and its row goes, though g names it. *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
