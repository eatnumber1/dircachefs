\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gone_rows_no_count_off ----------------------
(***************************************************************************)
(* Not the code: a removal that cannot read the object records nothing of  *)
(* its link count (the code before row F3078).                             *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: RemovedRowsGo is violated:  *)
(* f's only link is removed and phase 3 cannot read it (EMFILE); a sync    *)
(* point clears its dirty row; no stop or start finds the row.             *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
