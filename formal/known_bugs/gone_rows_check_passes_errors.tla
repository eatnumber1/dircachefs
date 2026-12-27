\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE gone_rows_check_passes_errors --------------------
(***************************************************************************)
(* Not the code: fsck.dcfs --with-source deletes rows though it could not  *)
(* read all of the source (rule 4 left out).                               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* the disk cannot read f, so that its name leads to no object and its     *)
(* handle says ESTALE.                                                     *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
