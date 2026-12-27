\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE gone_rows_check_asks_no_handle -------------------
(***************************************************************************)
(* Not the code: fsck.dcfs --with-source deletes the row of an object that *)
(* no name led to and does not ask its handle (rule 6 left out).           *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* another program moves f during the walk, which misses it.               *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
