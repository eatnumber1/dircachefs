\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_read_visit_without_mutex --------------------
(***************************************************************************)
(* The writer ends a reader's transaction without its mutex.               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: OneState is violated: the   *)
(* reader is between its two statements; the second sees a newer state     *)
(* than the first.                                                         *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
