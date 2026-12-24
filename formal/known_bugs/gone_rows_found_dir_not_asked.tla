\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE gone_rows_found_dir_not_asked -------------------
(***************************************************************************)
(* Not the code: a directory that a recovering start first finds is taken  *)
(* for one whose names the cache never knew.                               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated: f*)
(* is moved out of g; its unlink begins and fails; g is removed; a power   *)
(* loss gives g back, with f in it; the start lists B again and finds g,   *)
(* which has no row; the backing cannot read f, g is not asked, and f's row*)
(* goes.                                                                   *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
