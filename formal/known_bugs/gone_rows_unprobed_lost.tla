\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE gone_rows_unprobed_lost ----------------------
(***************************************************************************)
(* Not the code: a row whose probe failed is taken for one whose object was*)
(* reached: nothing says any more that a removal took its only link.       *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptRowsGo is violated: f's *)
(* only link is removed; crash; the start's probe of f's row fails         *)
(* (EMFILE), and the start goes on; while B is not listed, no later start  *)
(* can decide the row.                                                     *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
