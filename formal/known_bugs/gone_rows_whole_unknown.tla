\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE gone_rows_whole_unknown ----------------------
(***************************************************************************)
(* Not the code: rule 3 does not ask whether a name is unknown.            *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated: A*)
(* and B are listed, each naming f; its link in A is removed; crash; the   *)
(* re-read of its name in B fails: no name holds f, and its row goes,      *)
(* though B names it.                                                      *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
