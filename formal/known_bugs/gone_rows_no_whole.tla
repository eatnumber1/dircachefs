\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE gone_rows_no_whole ------------------------
(***************************************************************************)
(* Not the code: no rule for a tree known whole (the code before row       *)
(* F3078).                                                                 *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: GoneRowsGo is violated: f,  *)
(* an O_TMPFILE file, is gone, and its row is left with no dirty row (a    *)
(* LINK of it failed, its count is 1, and the stop's delete was refused):  *)
(* every directory is listed, and the row stays for ever.                  *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
