\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gone_rows_closed_asked ----------------------
(***************************************************************************)
(* Not the code: a covered directory is asked as any other, and what is    *)
(* below it forgotten, at every start.                                     *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ClosedRowsGo is violated: g *)
(* is in B, which is closed; f's only link is removed; crash; every start  *)
(* lists B, and may list no more: the other directory that may hold f's    *)
(* name is never asked, and its row stays for ever.                        *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
