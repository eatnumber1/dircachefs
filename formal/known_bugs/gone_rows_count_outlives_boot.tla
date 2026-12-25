\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE gone_rows_count_outlives_boot -------------------
(***************************************************************************)
(* The code before F3078: a start deletes the row of a file with no name   *)
(* and a recorded link count of 0 on any boot (ForgetUnnamedRows).         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* f's only link is removed, which the database keeps and the power loss   *)
(* undoes on the backing; the next start deletes f's row.                  *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
