\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE gone_rows_no_retry ------------------------
(***************************************************************************)
(* Not the code: a refused delete is not tried again (the code before row  *)
(* F3078).                                                                 *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: RemovedRowsGo is violated:  *)
(* f's last link is removed and the database refuses the delete; a sync    *)
(* point clears its dirty row; no stop or start finds the row.             *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
