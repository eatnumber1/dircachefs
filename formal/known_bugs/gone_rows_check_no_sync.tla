\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gone_rows_check_no_sync -----------------------
(***************************************************************************)
(* Not the code: fsck.dcfs --with-source does not sync the backing before  *)
(* it deletes a row (rule 7 left out).                                     *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* f's only link is removed; the check deletes its row, durably; the power *)
(* loss undoes the removal, and f is back without its row.                 *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
