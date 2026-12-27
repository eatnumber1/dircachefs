\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gone_rows_check_trusts_count --------------------
(***************************************************************************)
(* Not the code: fsck.dcfs --with-source takes a recorded count of at most *)
(* 1 for no link outside SOURCE (rule 5 left out).                         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* f has a link outside SOURCE; its one in SOURCE is removed and phase 3   *)
(* cannot read it, which takes one off the count; the check cannot read f  *)
(* either, and its handle says ESTALE.                                     *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
