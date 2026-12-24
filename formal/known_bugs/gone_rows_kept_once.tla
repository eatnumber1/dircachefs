\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE gone_rows_kept_once ------------------------
(***************************************************************************)
(* Not the code: a row that a start could not decide is decided by a later *)
(* one only if it is still dirty.                                          *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptRowsGo is violated: f's *)
(* only link is removed; crash; the start cannot read all it asks for and  *)
(* keeps f's row; a sync point clears its dirty row: no later start looks  *)
(* at it again.                                                            *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
